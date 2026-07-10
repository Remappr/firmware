/*
 * Remappr personality output adapter (§F, Phase F). Translates the behavior
 * engine's discrete action callbacks into semantic actions, resolves them
 * against the boot personality, and forwards the resolved descriptor to the
 * app's route sink. Zero Zephyr dependency — native_sim-tested. See
 * include/remappr/personality_adapter.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/personality_adapter.h>
#include <remappr/behavior.h>

/* One adapter per image (the app owns a single engine). */
static struct {
	enum remappr_personality     personality;
	remappr_personality_route_cb route;
	void                        *user;
} adapter;

/* Resolve @p a for the active personality and, if emittable, route it. */
static void emit(const struct remappr_action *a, bool pressed)
{
	struct remappr_output_descriptor desc;

	if (remappr_action_resolve(adapter.personality, a, pressed, &desc) ==
		    REMAPPR_ACTION_OK &&
	    adapter.route != NULL) {
		adapter.route(adapter.user, &desc);
	}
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

void remappr_personality_adapter_init(struct remappr_engine *engine,
				      enum remappr_personality personality,
				      remappr_personality_route_cb route,
				      void *user)
{
	adapter.personality = personality;
	adapter.route = route;
	adapter.user = user;

	remappr_engine_set_system_cb(engine, on_system, NULL);
	remappr_engine_set_mouse_cb(engine, on_mouse, NULL);
	remappr_engine_set_output_cb(engine, on_output, NULL);
	remappr_engine_set_lighting_cb(engine, on_lighting, NULL);
}

enum remappr_personality remappr_personality_adapter_active(void)
{
	return adapter.personality;
}
