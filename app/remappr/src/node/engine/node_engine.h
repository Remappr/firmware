/*
 * The input runtime of every node function (behavior-editing plan §1): the one
 * behavior engine over the node's positions, its keymap from the active config,
 * and the output routes it drives.
 *
 * Button contract. A direct action (TBL_ACTION_BINDING) wins and never enters
 * the engine. Otherwise, while the config carries a keymap, a button edge goes
 * to the engine: layers, tap-hold and macros apply, a transparent cell down to
 * the base runs the button's native control (the node's native callback), a
 * &block cell consumes it. The engine keeps each press's owner, so a release
 * goes where its press went across layer and config changes. A config with no
 * keymap leaves the engine idle and every button native, as 0.1.0 did. A
 * keyboard has no native controls: it gives a fallback keymap, which runs
 * whenever the config's does not.
 *
 * The store gate checks limits and references without writing the live map.
 * Apply releases held outputs before reusing the decode pools.
 *
 * Everything runs on the node's loop thread (its control poll carries COMMIT).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_ENGINE_H_
#define REMAPPR_NODE_ENGINE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/action.h>
#include <remappr/behavior.h>

struct remappr_action_binding;
struct remappr_config_pools;
struct remappr_control;

/** What the node gives the runtime. */
struct node_engine_desc {
	/** Button positions the node has (keymap positions 0..positions-1). */
	uint16_t positions;
	/** Run position @p pos's native control (required with
	 *  CONFIG_REMAPPR_BEHAVIOR_NATIVE_FALLBACK). */
	void (*native)(uint16_t pos, bool pressed);
	/** &mouse sink (pointer ops); NULL = this node has no pointer route. */
	remappr_mouse_cb mouse;
	/** The keymap to run without a config's; NULL = the engine idles
	 *  (a keyboard must give one). */
	const struct remappr_keymap *fallback;
	/** Register the function's own sinks, over the shared ones; may be NULL. */
	void (*sinks)(struct remappr_engine *e);
};

/** Bring the runtime up on the node's positions (boot, before the config). */
void node_engine_init(const struct node_engine_desc *desc);

/** The one engine, for what a function does with it beyond this interface. Loop
 *  thread only. */
struct remappr_engine *node_engine_get(void);

/** The store gate: the keymap tables of @p blob, if any, decode against this
 *  node's pools and positions, and no combo names a position that @p direct
 *  (@p direct_count decoded TBL_ACTION_BINDING records) binds directly. Encoder
 *  and slider bindings name only what the node has (node_counts.h).
 *  @return REMAPPR_CONFIG_OK or a negative remappr_config_result. */
int node_engine_check(const uint8_t *blob, size_t len,
		      const struct remappr_action_binding *direct, uint16_t direct_count);

/** A host's new config: only behaviors, families and outputs this build has
 *  (remappr_config_check_families), only system verbs and output actions the
 *  node does (node_sinks.h), only macro calls the player makes, and no encoder
 *  or slider binding without the keymap it runs through. */
int node_engine_check_push(const uint8_t *blob, size_t len);

/** Activate @p blob's keymap (NULL or no keymap: the fallback, else the engine
 *  goes idle). Held outputs are released first. @return REMAPPR_CONFIG_OK or the
 *  decode error, in which case the fallback runs. */
int node_engine_apply(const uint8_t *blob, size_t len);

/** The config's keymap while it runs, else NULL. */
const struct remappr_keymap *node_engine_config_keymap(void);

/** Does a keymap own button @p pos (not native-only)? */
bool node_engine_owns(uint16_t pos);

/** One physical edge of button @p pos at @p time_us (0 = now; call only when
 *  node_engine_owns()). The engine runs up to that time, so a press and a
 *  release that waited in the queue keep their distance; node_engine_poll()
 *  then fires what fell due since. */
void node_engine_edge(uint16_t pos, bool pressed, uint32_t time_us);

/** The edge alone, for a function that posts a whole burst and leaves it to
 *  node_engine_poll(): the engine replays it in the order of the times.
 *  @return the edge's time. */
uint32_t node_engine_post(uint16_t pos, bool pressed, uint32_t time_us);

/** Run the engine up to now. */
void node_engine_run(void);

#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
/** Encoder @p index turned one detent (@p dir: enum remappr_encoder_dir): its
 *  TBL_ENCODER binding on the active layer runs as one tap. An entry owns its
 *  encoder on its layer, so a direction it leaves empty does nothing.
 *  @return false when the encoder's native control is to run (a mouse's wheel):
 *  no keymap, no entry for this layer, or &pass in this direction. */
bool node_engine_encoder(uint8_t index, int32_t dir);
#endif

#if defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
/** A slider moved: its TBL_SLIDER binding on the active layer. The hook for
 *  remappr_slider_poll(). */
enum remappr_slider_result node_engine_slider(const struct remappr_slider_move *mv,
					      struct remappr_slider_level *level);
#endif

/** The node has a route for a direct Consumer action (node_engine_consumer). */
#if defined(CONFIG_REMAPPR_NODE_ENGINE) && defined(CONFIG_REMAPPR_HOST_LINK) &&                    \
	REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL
#define NODE_ENGINE_HAS_CONSUMER 1

/** Hold media key @p usage (0 = release) for the direct action on button
 *  @p pos, merged with the keymap's own; a new config releases it. */
void node_engine_consumer(uint16_t pos, uint16_t usage);
#endif

/** Run the posted edges and the due deadlines (tap-hold, macros, ...). Once per
 *  loop pass (main.c). @return true when there were any (outputs may have
 *  changed). */
bool node_engine_poll(void);

#if defined(CONFIG_REMAPPR_HOST_LINK)
/** Re-drive the engine's current settled report once the host-link arbiter says
 *  a report no host took left the host stale (remappr_host_link_replay_due()): a
 *  dropped release must not stay held on the host until the next key event. This
 *  also pays owed media and pointer releases. Once per loop pass (main.c), cheap
 *  when idle. */
void node_engine_report_retry(void);
/** @p wait_us, at most 50 ms while a retry is pending and the node is not asleep. */
uint32_t node_engine_retry_wait_us(uint32_t wait_us);
/** Re-drive it through the arbiter now (a link switch). */
void node_engine_report_redrive(void);
#endif

/** @p wait_us shortened to the engine's next deadline. */
uint32_t node_engine_wait_us(uint32_t wait_us);

/** The pointer moved: &autolayer pushes its layer and pops it after
 *  @p idle_ms without motion (0 = the build default). */
void node_engine_pointer_active(uint16_t idle_ms);

/** GET_BEHAVIORS, GET_TABLE_LIMITS and GET_OP_SUPPORT pages (struct
 *  remappr_control_keymap_ops), for a function with keymap verbs of its own. */
int node_engine_behaviors(void *user, uint8_t start, uint8_t *buf, size_t cap);
int node_engine_table_limits(void *user, uint16_t start, uint8_t *buf, size_t cap);
int node_engine_op_support(void *user, uint16_t start, uint8_t *buf, size_t cap);

/** The active layer (0 with no keymap). */
uint8_t node_engine_layer(void);

/** Release everything the engine holds (a link loss, a reset). */
void node_engine_quiesce(void);

/** The active decode pools (capacities = what a config may use). */
const struct remappr_config_pools *node_engine_pools(void);

/** Wire the KEYBOARD-namespace layer and keymap verbs (GET_KEYMAP_BOUNDS,
 *  GET_BEHAVIORS, GET_TABLE_LIMITS, layer state) into @p c. */
void node_engine_control_wire(struct remappr_control *c);

#endif /* REMAPPR_NODE_ENGINE_H_ */
