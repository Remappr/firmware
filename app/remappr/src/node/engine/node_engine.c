/*
 * The shared input runtime of a mouse or joystick node (node_engine.h;
 * behavior-editing plan §1).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/behavior.h>
#include <remappr/behavior_info.h>
#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/table_limits.h>
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h>
#endif

#include "node_counts.h" /* the function's own: what this node has */
#include "node_engine.h"
#include "node_sinks.h"

LOG_MODULE_REGISTER(remappr_node_engine, LOG_LEVEL_INF);

#define NE_LAYERS CONFIG_REMAPPR_NODE_ENGINE_LAYERS
#define NE_CELLS  (NE_LAYERS * NODE_POSITIONS)

/* One binding per encoder or slider and layer, plus an any-layer one. */
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
#define NE_ENCODER_BINDINGS (NODE_ENCODERS * (NE_LAYERS + 1))
#else
#define NE_ENCODER_BINDINGS 0
#endif
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
#define NE_SLIDER_BINDINGS (NODE_SLIDERS * (NE_LAYERS + 1))
#else
#define NE_SLIDER_BINDINGS 0
#endif
BUILD_ASSERT(NE_ENCODER_BINDINGS <= UINT8_MAX && NE_SLIDER_BINDINGS <= UINT8_MAX,
	     "encoder/slider binding pools are counted in a u8");

/* A detent or slider step taps the slot past the keymap. */
#define NE_ENGINE_POSITIONS                                                                        \
	(NODE_POSITIONS + ((NE_ENCODER_BINDINGS + NE_SLIDER_BINDINGS) > 0 ? 1 : 0))
BUILD_ASSERT(NE_ENGINE_POSITIONS <= REMAPPR_BEHAVIOR_POSITIONS_MAX,
	     "the node has more buttons than CONFIG_REMAPPR_BEHAVIOR_POSITIONS_MAX");

/* Validation uses only capacities. Apply owns the one set of backing arrays. */
struct ne_set {
	struct remappr_behavior behaviors[CONFIG_REMAPPR_NODE_ENGINE_CFG_BEHAVIORS];
	struct remappr_behavior cells[NE_CELLS];
	struct remappr_behavior subs[CONFIG_REMAPPR_NODE_ENGINE_CFG_SUBS];
#if defined(CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD)
	uint16_t trigger_pos[CONFIG_REMAPPR_NODE_ENGINE_CFG_TRIGGER_POSITIONS];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_MACROS)
	struct remappr_macro macros[CONFIG_REMAPPR_NODE_ENGINE_CFG_MACROS];
	struct remappr_macro_step steps[CONFIG_REMAPPR_NODE_ENGINE_CFG_MACRO_STEPS];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_COMBOS)
	struct remappr_combo combos[CONFIG_REMAPPR_NODE_ENGINE_CFG_COMBOS];
	uint16_t combo_pos[CONFIG_REMAPPR_NODE_ENGINE_CFG_COMBO_POSITIONS];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS)
	struct remappr_conditional conds[CONFIG_REMAPPR_NODE_ENGINE_CFG_CONDITIONALS];
	uint8_t cond_if[CONFIG_REMAPPR_NODE_ENGINE_CFG_CONDITIONAL_IFS];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_KEY_OVERRIDES)
	struct remappr_key_override overrides[CONFIG_REMAPPR_NODE_ENGINE_CFG_KEY_OVERRIDES];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_SEQUENCES)
	struct remappr_leader_seq leaders[CONFIG_REMAPPR_NODE_ENGINE_CFG_LEADERS];
	uint8_t leader_usages[CONFIG_REMAPPR_NODE_ENGINE_CFG_LEADER_USAGES];
#endif
#if NE_ENCODER_BINDINGS > 0
	struct remappr_encoder encoders[NE_ENCODER_BINDINGS];
#endif
#if NE_SLIDER_BINDINGS > 0
	struct remappr_slider_binding sliders[NE_SLIDER_BINDINGS];
#endif
};

static struct ne_set storage;
static struct remappr_config_pools pools;
static struct remappr_keymap keymap;
static bool active;   /* a config keymap is loaded */

/* No keymap: no positions, so no cell, and node_engine_owns() is false. */
static const struct remappr_keymap idle_km = {.num_layers = 1, .default_tapping_term_ms = 200};

static struct remappr_engine eng;
static struct remappr_pos_state eng_pos[NE_ENGINE_POSITIONS];
static struct node_engine_desc node;
static bool tap_passed; /* the detent's binding was &pass */

static uint32_t now_us(void)
{
	return k_ticks_to_us_floor32(k_uptime_ticks());
}

static void pools_bind(void)
{
	struct ne_set *s = &storage;

	pools = (struct remappr_config_pools){
		.behaviors = s->behaviors, .behaviors_cap = ARRAY_SIZE(s->behaviors),
		.cells = s->cells, .cells_cap = ARRAY_SIZE(s->cells),
		.subs = s->subs, .subs_cap = ARRAY_SIZE(s->subs),
#if defined(CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD)
		.trigger_positions = s->trigger_pos,
		.trigger_positions_cap = ARRAY_SIZE(s->trigger_pos),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_MACROS)
		.macros = s->macros, .macros_cap = ARRAY_SIZE(s->macros),
		.macro_steps = s->steps, .macro_steps_cap = ARRAY_SIZE(s->steps),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_COMBOS)
		.combos = s->combos, .combos_cap = ARRAY_SIZE(s->combos),
		.combo_positions = s->combo_pos,
		.combo_positions_cap = ARRAY_SIZE(s->combo_pos),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS)
		.conditionals = s->conds, .conditionals_cap = ARRAY_SIZE(s->conds),
		.conditional_if = s->cond_if,
		.conditional_if_cap = ARRAY_SIZE(s->cond_if),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_KEY_OVERRIDES)
		.key_overrides = s->overrides,
		.key_overrides_cap = ARRAY_SIZE(s->overrides),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_SEQUENCES)
		.leaders = s->leaders, .leaders_cap = ARRAY_SIZE(s->leaders),
		.leader_usages = s->leader_usages,
		.leader_usages_cap = ARRAY_SIZE(s->leader_usages),
#endif
#if NE_ENCODER_BINDINGS > 0
		.encoders = s->encoders, .encoders_cap = ARRAY_SIZE(s->encoders),
#endif
#if NE_SLIDER_BINDINGS > 0
		.sliders = s->sliders, .sliders_cap = ARRAY_SIZE(s->sliders),
#endif
	};
}

/* ---- outputs -------------------------------------------------------------- */

/* Keyboard keys, media keys and system control ride the one active host link
 * (USB keyboard interface, the dongle, or the coordinator). A link with no such
 * leg drops them; the build only counts the output where a route exists. */
static void report(void *user, const struct remappr_kbd_state *state)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_HOST_LINK)
	(void)remappr_host_link_submit(state);
#else
	ARG_UNUSED(state);
#endif
}

#if REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL && defined(CONFIG_REMAPPR_HOST_LINK)
static void consumer(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	remappr_host_link_consumer(usage);
}
#endif

#if REMAPPR_BH_BUILT_SYSCONTROL && defined(CONFIG_REMAPPR_HOST_LINK)
static void sysctrl(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	remappr_host_link_sysctrl(usage);
}
#endif

static void native(void *user, uint16_t pos, bool pressed)
{
	ARG_UNUSED(user);
	if (NE_ENGINE_POSITIONS > NODE_POSITIONS && pos >= NODE_POSITIONS) {
		tap_passed = true; /* the tap slot is no button */
		return;
	}
	node.native(pos, pressed);
}

/* remappr_engine_init() clears every sink: register them after each init. */
static void sinks_register(void)
{
	remappr_engine_set_native_cb(&eng, native, NULL);
	if (node.mouse != NULL) {
		remappr_engine_set_mouse_cb(&eng, node.mouse, NULL);
	}
#if REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL && defined(CONFIG_REMAPPR_HOST_LINK)
	remappr_engine_set_consumer_cb(&eng, consumer, NULL);
#endif
#if REMAPPR_BH_BUILT_SYSCONTROL && defined(CONFIG_REMAPPR_HOST_LINK)
	remappr_engine_set_sysctrl_cb(&eng, sysctrl, NULL);
#endif
#if REMAPPR_BH_BUILT_SYSTEM
	remappr_engine_set_system_cb(&eng, node_system_action, NULL);
#endif
#if REMAPPR_BH_BUILT_OUTPUT && defined(CONFIG_REMAPPR_BLE)
	remappr_engine_set_output_cb(&eng, node_output_action, NULL);
#endif
#if REMAPPR_BH_BUILT_LIGHT && defined(CONFIG_REMAPPR_RGB_LED)
	remappr_engine_set_lighting_cb(&eng, node_lighting_action, NULL);
#endif
#if REMAPPR_BH_BUILT_PERIPHERAL && defined(CONFIG_REMAPPR_HAPTIC_SVC)
	remappr_engine_set_peripheral_cb(&eng, node_peripheral_action, NULL);
#endif
}

void node_engine_init(const struct node_engine_desc *desc)
{
	node = *desc;
	if (node.positions > NODE_POSITIONS) {
		LOG_ERR("%u buttons, room for %u", node.positions, NODE_POSITIONS);
		node.positions = NODE_POSITIONS;
	}
	pools_bind();
	active = false;
	remappr_engine_set_positions(&eng, eng_pos, ARRAY_SIZE(eng_pos));
	remappr_engine_init(&eng, &idle_km, report, NULL);
	sinks_register();
}

/* ---- config --------------------------------------------------------------- */

static bool has_keymap(const uint8_t *blob, size_t len)
{
	uint16_t ver;
	const uint8_t *data;
	uint32_t dlen;

	return blob != NULL &&
	       remappr_blob_find_table(blob, len, REMAPPR_TBL_LAYER, &ver, &data, &dlen);
}

int node_engine_check(const uint8_t *blob, size_t len,
		      const struct remappr_action_binding *direct, uint16_t direct_count)
{
	if (!has_keymap(blob, len)) {
		return REMAPPR_CONFIG_OK; /* native buttons, as 0.1.0 */
	}

	/* A direct-action button cannot participate in a chord. Check that
	 * while walking wire positions, before touching any live pool. */
	bool excluded[NODE_POSITIONS] = {false};
	const struct remappr_input_bounds bounds = {
		.max_positions = node.positions,
		.max_layers = NE_LAYERS,
		.direct = excluded,
	};

	for (uint16_t i = 0; i < direct_count; i++) {
		if (direct[i].position < node.positions) {
			excluded[direct[i].position] = true;
		}
	}
	int rc = remappr_config_check_input_keymap(blob, len, &pools, &bounds);

	/* Without the decoder, the keymap check refused any binding. */
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
	rc = (rc != REMAPPR_CONFIG_OK) ? rc
				       : remappr_config_encoders_check(blob, len, NODE_ENCODERS);
#endif
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
	rc = (rc != REMAPPR_CONFIG_OK) ? rc : remappr_config_sliders_check(blob, len, NODE_SLIDERS);
#endif
	return (rc != REMAPPR_CONFIG_OK)
		       ? rc
		       : remappr_config_check_peripherals(blob, len, NODE_PERIPHERAL_KINDS);
}

int node_engine_check_push(const uint8_t *blob, size_t len)
{
	int rc = remappr_config_check_families(blob, len);

	/* With no keymap the engine is idle: such a binding would do nothing. */
	if (rc == REMAPPR_CONFIG_OK && !has_keymap(blob, len)) {
		rc = remappr_config_encoders_check(blob, len, 0U);
		rc = (rc != REMAPPR_CONFIG_OK) ? rc : remappr_config_sliders_check(blob, len, 0U);
	}
	/* A verb this node does not do is refused, not a dead button. */
	if (rc == REMAPPR_CONFIG_OK && REMAPPR_BH_BUILT_SYSTEM) {
		rc = remappr_config_check_verbs(blob, len, REMAPPR_BH_SYSTEM, NODE_SYSTEM_VERBS);
	}
	if (rc == REMAPPR_CONFIG_OK && REMAPPR_BH_BUILT_OUTPUT) {
		rc = remappr_config_check_verbs(blob, len, REMAPPR_BH_OUTPUT, NODE_OUTPUT_ACTIONS);
	}
#if defined(CONFIG_REMAPPR_BEHAVIOR_MACROS)
	uint8_t nested[CONFIG_REMAPPR_NODE_ENGINE_CFG_MACROS];

	rc = (rc != REMAPPR_CONFIG_OK)
		     ? rc
		     : remappr_config_check_macro_calls(blob, len, nested, ARRAY_SIZE(nested));
#endif
	return rc;
}

int node_engine_apply(const uint8_t *blob, size_t len)
{
	/* The store gate checked the candidate without touching the old map.
	 * Release its outputs before overwriting storage on the node loop. */
	remappr_engine_quiesce(&eng);
	remappr_engine_set_keymap(&eng, &idle_km);
	active = false;
	if (!has_keymap(blob, len)) {
		return REMAPPR_CONFIG_OK;
	}
	int rc = remappr_config_decode_keymap(blob, len, &pools, &keymap);

	if (rc == REMAPPR_CONFIG_OK) {
		active = true;
		remappr_engine_set_keymap(&eng, &keymap);
		LOG_INF("Keymap: %u layers x %u buttons", keymap.num_layers,
			keymap.num_positions);
		return REMAPPR_CONFIG_OK;
	}
	LOG_ERR("Keymap failed to decode (%d); buttons native", rc);
	return rc;
}

/* ---- events --------------------------------------------------------------- */

bool node_engine_owns(uint16_t pos)
{
	return active && pos < keymap.num_positions;
}

void node_engine_edge(uint16_t pos, bool pressed, uint32_t time_us)
{
	const struct remappr_key_event ev = {
		.position = pos, .pressed = pressed,
		.time_us = (time_us != 0U) ? time_us : now_us(),
	};

	(void)remappr_engine_post(&eng, &ev);
	remappr_engine_pump(&eng, ev.time_us);
}

/* The binding is the active layer's, so a hold that fell due before the turn
 * or the move counts first. */
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
bool node_engine_encoder(uint8_t index, int32_t dir)
{
	if (!active || keymap.num_encoders == 0U) {
		return false;
	}
	remappr_engine_pump(&eng, now_us());
	tap_passed = false;
	return remappr_engine_encoder(&eng, index, (enum remappr_encoder_dir)dir) && !tap_passed;
}
#endif

#if defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
enum remappr_slider_result node_engine_slider(const struct remappr_slider_move *mv,
					      struct remappr_slider_level *level)
{
	remappr_engine_pump(&eng, now_us());
	return remappr_engine_slider(&eng, mv, level);
}
#endif

#if defined(NODE_ENGINE_HAS_CONSUMER)
void node_engine_consumer(uint16_t pos, uint16_t usage)
{
	remappr_engine_binding_consumer(&eng, pos, usage);
}
#endif

bool node_engine_poll(void)
{
	uint32_t now;
	uint32_t due;

	if (!active) {
		return false;
	}
	now = now_us();
	if (!remappr_engine_next_deadline(&eng, now, &due) || (int32_t)(due - now) > 0) {
		return false;
	}
	remappr_engine_pump(&eng, now);
	return true;
}

uint32_t node_engine_wait_us(uint32_t wait_us)
{
	uint32_t now;
	uint32_t due;

	if (!active) {
		return wait_us;
	}
	now = now_us();
	if (!remappr_engine_next_deadline(&eng, now, &due)) {
		return wait_us;
	}

	const int32_t left = (int32_t)(due - now);

	return MIN(wait_us, (left > 0) ? (uint32_t)left : 0U);
}

void node_engine_pointer_active(uint16_t idle_ms)
{
	if (active) {
		remappr_engine_pointer_active(&eng, now_us(), idle_ms);
	}
}

uint8_t node_engine_layer(void)
{
	return remappr_engine_active_layer(&eng);
}

void node_engine_quiesce(void)
{
	remappr_engine_quiesce(&eng);
}

const struct remappr_config_pools *node_engine_pools(void)
{
	return &pools;
}

/* ---- KEYBOARD-namespace verbs (plan §2) ------------------------------------ */

static int layer_set_base(void *user, uint8_t layer)
{
	ARG_UNUSED(user);
	return remappr_engine_set_base_layer(&eng, layer) ? 0 : -1;
}

static void layer_get_state(void *user, uint8_t *base, uint8_t *act, uint8_t *count)
{
	ARG_UNUSED(user);
	*base = remappr_engine_base_layer(&eng);
	*act = remappr_engine_active_layer(&eng);
	*count = remappr_engine_num_layers(&eng);
}

static const struct remappr_control_layer_ops layer_ops = {
	.set_base = layer_set_base,
	.get_state = layer_get_state,
};

static uint16_t keymap_count(void *user)
{
	ARG_UNUSED(user);
	return node.positions;
}

/* No key labels or geometry: GET_INPUT_LAYOUT draws the node. */
static int keymap_get(void *user, uint16_t idx, struct remappr_keymap_pos *out)
{
	ARG_UNUSED(user);
	if (idx >= node.positions) {
		return -1;
	}
	memset(out, 0, sizeof(*out));
	return 0;
}

static void keymap_bounds(void *user, uint8_t *max_layers, uint8_t *active_layers,
			  uint16_t *num_positions)
{
	ARG_UNUSED(user);
	*max_layers = (uint8_t)NE_LAYERS;
	*active_layers = active ? keymap.num_layers : 1U;
	*num_positions = node.positions;
}

static int behaviors(void *user, uint8_t start, uint8_t *buf, size_t cap)
{
	struct remappr_behavior_usage u;

	ARG_UNUSED(user);
	remappr_behavior_usage_scan(active ? &keymap : NULL, &u);
	return remappr_behavior_list(&u, start, buf, cap);
}

static int table_limits(void *user, uint16_t start, uint8_t *buf, size_t cap)
{
	ARG_UNUSED(user);
	return remappr_table_limits_page(node_engine_pools(), start, buf, cap);
}

static int op_support(void *user, uint16_t start, uint8_t *buf, size_t cap)
{
	ARG_UNUSED(user);
	return remappr_op_support_page(NODE_PERIPHERAL_KINDS, start, buf, cap);
}

static const struct remappr_control_keymap_ops keymap_ops = {
	.count = keymap_count,
	.get = keymap_get,
	.bounds = keymap_bounds,
	.behaviors = behaviors,
	.table_limits = table_limits,
	.op_support = op_support,
};

void node_engine_control_wire(struct remappr_control *c)
{
	remappr_control_set_layer_ops(c, &layer_ops, NULL);
	remappr_control_set_keymap_ops(c, &keymap_ops, NULL);
}
