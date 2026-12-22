/*
 * Remappr personality output adapter (§F, Phase F). Translates the behavior
 * engine's discrete action callbacks into semantic actions, resolves them
 * against the boot personality, and forwards the resolved descriptor to the
 * app's route sink. Zero Zephyr dependency — native_sim-tested. See
 * subsys/remappr/personality/include/remappr/personality_adapter.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/personality_adapter.h>
#include <remappr/behavior.h>
#include <remappr/config_blob.h> /* struct remappr_action_binding (TBL_ACTION_BINDING) */

/* One adapter per image (the app owns a single engine). */
static struct {
	struct remappr_engine       *engine;
	enum remappr_personality     personality;
	const struct remappr_action_caps *caps;
	remappr_personality_route_cb route;
	void                        *user;
} adapter;

/* The decoded §F action-binding table (borrowed; NULL until a config loads). */
static const struct remappr_action_binding *act_bindings;
static size_t act_binding_count;

/* Resolve @p a for this node and, if emittable, route it. @return true when it
 * was routed. */
static bool emit(const struct remappr_action *a, bool pressed)
{
	struct remappr_output_descriptor desc;

	if (remappr_action_resolve(adapter.personality, adapter.caps, a, pressed, &desc) !=
		    REMAPPR_ACTION_OK ||
	    adapter.route == NULL) {
		return false;
	}
	adapter.route(adapter.user, &desc);
	return true;
}

static void on_system(void *user, enum remappr_system_action action)
{
	struct remappr_action a = remappr_action_system(action);

	(void)user;
	emit(&a, true); /* system verbs fire on press only */
}

static void on_mouse(void *user, enum remappr_mouse_op op, uint8_t code,
		     bool pressed)
{
	struct remappr_action a = remappr_action_pointer(op, code, 0);

	(void)user;
	emit(&a, pressed); /* press/release edge carried through */
}

static void on_output(void *user, enum remappr_output_action action,
		      uint8_t profile)
{
	struct remappr_action a = remappr_action_output(action, profile);

	(void)user;
	emit(&a, true);
}

static void on_lighting(void *user, const struct remappr_lighting_event *ev)
{
	struct remappr_action a = remappr_action_lighting(ev);

	(void)user;
	emit(&a, true);
}

static void on_consumer(void *user, uint16_t usage)
{
	struct remappr_action a = remappr_action_consumer(usage);

	(void)user;
	/* The engine emits the usage on press and 0 on release; carry that edge so
	 * the media key releases (adapter_route forwards 0) instead of latching. */
	emit(&a, usage != 0U);
}

void remappr_personality_adapter_init(struct remappr_engine *engine,
				      enum remappr_personality personality,
				      const struct remappr_action_caps *caps,
				      remappr_personality_route_cb route,
				      void *user)
{
	adapter.engine = engine;
	adapter.personality = personality;
	adapter.caps = caps;
	adapter.route = route;
	adapter.user = user;

	remappr_engine_set_system_cb(engine, on_system, NULL);
	remappr_engine_set_mouse_cb(engine, on_mouse, NULL);
	remappr_engine_set_output_cb(engine, on_output, NULL);
	remappr_engine_set_lighting_cb(engine, on_lighting, NULL);
	remappr_engine_set_consumer_cb(engine, on_consumer, NULL);
}

enum remappr_personality remappr_personality_adapter_active(void)
{
	return adapter.personality;
}

// pattern-check: skip §F action-binding table holder + lookup reusing emit(), no abstraction
void remappr_personality_adapter_set_action_bindings(
	const struct remappr_action_binding *bindings, size_t count)
{
	act_bindings = bindings;
	act_binding_count = (bindings != NULL) ? count : 0U;
}

/* A Consumer binding shares the engine's one-usage channel, so its edges go
 * through the engine's held owner and come back via on_consumer. */
static bool emit_binding(uint16_t position, const struct remappr_action *a, bool pressed)
{
	struct remappr_output_descriptor desc;

	if (a->kind != REMAPPR_ACT_CONSUMER || adapter.engine == NULL) {
		return emit(a, pressed);
	}
	if (remappr_action_resolve(adapter.personality, adapter.caps, a, pressed, &desc) !=
	    REMAPPR_ACTION_OK) {
		return false;
	}
	remappr_engine_binding_consumer(adapter.engine, position,
					pressed ? desc.u.consumer.usage : 0U);
	return true;
}

bool remappr_personality_adapter_key(uint16_t position, bool pressed)
{
	for (size_t i = 0U; i < act_binding_count; i++) {
		if (act_bindings[i].position == position) {
			return emit_binding(position, &act_bindings[i].action, pressed);
		}
	}
	return false;
}
