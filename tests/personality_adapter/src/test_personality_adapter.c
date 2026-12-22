/*
 * Personality output adapter integration tests (§F, Phase F). Drives a real
 * behavior engine through the adapter and asserts that each discrete engine
 * action (system / mouse / output / lighting) is translated, resolved against
 * the active personality, and forwarded to the route sink as the right output
 * descriptor — and that a node which cannot carry a kind out drops it (the
 * route sink is never called). The keyboard bitmap path is untouched.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/personality_adapter.h>
#include <remappr/behavior.h>
#include <remappr/function.h>
#include <remappr/config_blob.h> /* struct remappr_action_binding */
#include <zephyr/ztest.h>

enum { POS_SYSTEM = 0, POS_LIGHTING, POS_MOUSE, POS_OUTPUT, NUM_POS };

/* Route-sink spy: records every resolved descriptor it is handed. */
struct spy {
	int                              count;
	struct remappr_output_descriptor last;
};

static void spy_route(void *user, const struct remappr_output_descriptor *desc)
{
	struct spy *s = user;

	s->count++;
	s->last = *desc;
}

static void noop_report(void *user, const struct remappr_kbd_state *state)
{
	(void)user;
	(void)state;
}

/* A 1-layer keymap, one discrete-action cell per position. */
static struct remappr_behavior cells[NUM_POS];
static struct remappr_keymap km;
static struct remappr_pos_state engine_pos[REMAPPR_BEHAVIOR_POSITIONS_MAX];
static struct remappr_engine engine;

/* The default keyboard and mouse images, and a mouse with every sink. */
static const struct remappr_action_caps kbd_caps = {
	.functions = REMAPPR_FN_KBD | REMAPPR_FN_CONSUMER | REMAPPR_FN_POINTER,
	.services = BIT(REMAPPR_ACT_OUTPUT) | BIT(REMAPPR_ACT_LIGHTING),
	.verbs = BIT_MASK(REMAPPR_SYS_ACTION_LAST + 1),
};
static const struct remappr_action_caps mouse_caps = {
	.functions = REMAPPR_FN_POINTER,
	.services = BIT(REMAPPR_ACT_DEVICE),
	.verbs = BIT(REMAPPR_SYS_BATTERY_SHOW),
};

static void setup_engine_caps(enum remappr_personality pers,
			      const struct remappr_action_caps *caps, struct spy *s)
{
	cells[POS_SYSTEM] = (struct remappr_behavior){
		.type = REMAPPR_BH_SYSTEM, .tap = REMAPPR_SYS_RESET };
	cells[POS_LIGHTING] = (struct remappr_behavior){
		.type = REMAPPR_BH_LIGHTING, .tap = REMAPPR_LIGHT_TOGGLE,
		.hold = REMAPPR_LIGHT_UNDERGLOW };
	cells[POS_MOUSE] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOUSE, .tap = REMAPPR_MOUSE_KEY,
		.hold = REMAPPR_MBTN_LEFT };
	cells[POS_OUTPUT] = (struct remappr_behavior){
		.type = REMAPPR_BH_OUTPUT, .tap = REMAPPR_OUT_BT_NEXT,
		.hold = REMAPPR_OUTPUT_NO_PROFILE };

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = NUM_POS,
		.default_tapping_term_ms = 200,
		.release_debounce_ms = 0, /* immediate release for a clean edge */
	};

	*s = (struct spy){0};
	remappr_engine_set_positions(&engine, engine_pos, REMAPPR_BEHAVIOR_POSITIONS_MAX);
	remappr_engine_init(&engine, &km, noop_report, NULL);
	remappr_personality_adapter_init(&engine, pers, caps, spy_route, s);
}

static void setup_engine(enum remappr_personality pers, struct spy *s)
{
	setup_engine_caps(pers, (pers == REMAPPR_PERSONALITY_MOUSE_NODE) ? &mouse_caps : &kbd_caps,
			  s);
}

/* ---- keyboard personality: emits all the discrete kinds it should ------- */

ZTEST(personality_adapter, test_keyboard_system_action_routed)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_KEYBOARD_NODE, &s);
	remappr_engine_key(&engine, POS_SYSTEM, true, 1000);

	zassert_equal(s.count, 1);
	zassert_equal(s.last.kind, REMAPPR_ACT_SYSTEM);
	zassert_equal(s.last.u.system.action, REMAPPR_SYS_RESET);
	zassert_equal(s.last.targets, REMAPPR_OUT_TGT_LOCAL);
}

ZTEST(personality_adapter, test_keyboard_lighting_action_routed)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_KEYBOARD_NODE, &s);
	remappr_engine_key(&engine, POS_LIGHTING, true, 1000);

	zassert_equal(s.count, 1);
	zassert_equal(s.last.kind, REMAPPR_ACT_LIGHTING);
	zassert_equal(s.last.u.lighting.action, REMAPPR_LIGHT_TOGGLE);
	zassert_equal(s.last.u.lighting.target, REMAPPR_LIGHT_UNDERGLOW);
}

ZTEST(personality_adapter, test_keyboard_output_action_routed)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_KEYBOARD_NODE, &s);
	remappr_engine_key(&engine, POS_OUTPUT, true, 1000);

	zassert_equal(s.count, 1);
	zassert_equal(s.last.kind, REMAPPR_ACT_OUTPUT);
	zassert_equal(s.last.u.output.action, REMAPPR_OUT_BT_NEXT);
}

ZTEST(personality_adapter, test_keyboard_pointer_press_and_release)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_KEYBOARD_NODE, &s);

	/* Mouse-keys ARE allowed on a keyboard: press then release both route. */
	remappr_engine_key(&engine, POS_MOUSE, true, 1000);
	zassert_equal(s.count, 1);
	zassert_equal(s.last.kind, REMAPPR_ACT_POINTER);
	zassert_equal(s.last.u.pointer.op, REMAPPR_MOUSE_KEY);
	zassert_equal(s.last.u.pointer.code, REMAPPR_MBTN_LEFT);
	zassert_true(s.last.pressed);

	remappr_engine_key(&engine, POS_MOUSE, false, 2000);
	zassert_equal(s.count, 2);
	zassert_false(s.last.pressed);
}

/* ---- a mouse: what its image has; the rest are dropped ------------------ */

ZTEST(personality_adapter, test_mouse_pointer_routed)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_MOUSE_NODE, &s);
	remappr_engine_key(&engine, POS_MOUSE, true, 1000);

	zassert_equal(s.count, 1);
	zassert_equal(s.last.kind, REMAPPR_ACT_POINTER);
}

ZTEST(personality_adapter, test_mouse_drops_lighting)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_MOUSE_NODE, &s);
	remappr_engine_key(&engine, POS_LIGHTING, true, 1000);

	/* This mouse has no lighting service -> UNSUPPORTED -> never routed. */
	zassert_equal(s.count, 0);
}

ZTEST(personality_adapter, test_mouse_drops_system)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_MOUSE_NODE, &s);
	remappr_engine_key(&engine, POS_SYSTEM, true, 1000);

	zassert_equal(s.count, 0);
}

/* The same mouse in an image that has the sinks routes both. */
ZTEST(personality_adapter, test_mouse_with_the_sinks_routes_lighting_and_system)
{
	struct spy s;

	setup_engine_caps(REMAPPR_PERSONALITY_MOUSE_NODE, &kbd_caps, &s);
	remappr_engine_key(&engine, POS_LIGHTING, true, 1000);
	zassert_equal(s.count, 1);
	zassert_equal(s.last.kind, REMAPPR_ACT_LIGHTING);
	remappr_engine_key(&engine, POS_SYSTEM, true, 1000);
	zassert_equal(s.count, 2);
	zassert_equal(s.last.kind, REMAPPR_ACT_SYSTEM);
}

ZTEST(personality_adapter, test_active_personality_reported)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_MOUSE_NODE, &s);
	zassert_equal(remappr_personality_adapter_active(),
		      REMAPPR_PERSONALITY_MOUSE_NODE);
}

/* ---- §F action bindings: position → semantic action, resolved + routed ---- */
// pattern-check: skip action-binding fixtures driving the adapter via the spy sink, no abstraction

static struct remappr_action_binding ab[3];

static void setup_bindings_keyboard(struct spy *s)
{
	setup_engine(REMAPPR_PERSONALITY_KEYBOARD_NODE, s);
	ab[0] = (struct remappr_action_binding){
		.position = 10, .action = remappr_action_keyboard(0x04, 0) }; /* 'A' */
	ab[1] = (struct remappr_action_binding){
		.position = 11,
		.action = remappr_action_pointer(REMAPPR_MOUSE_KEY,
						 REMAPPR_MBTN_LEFT, 0) };
	ab[2] = (struct remappr_action_binding){
		.position = 12,
		.action = remappr_action_system(REMAPPR_SYS_RESET) };
	remappr_personality_adapter_set_action_bindings(ab, 3);
}

ZTEST(personality_adapter, test_action_binding_keyboard_routed)
{
	struct spy s;

	setup_bindings_keyboard(&s);
	zassert_true(remappr_personality_adapter_key(10, true));
	zassert_equal(s.count, 1);
	zassert_equal(s.last.kind, REMAPPR_ACT_KEYBOARD);
	zassert_equal(s.last.u.kbd.usage, 0x04);
	zassert_true(s.last.pressed);
	/* the release edge is carried through */
	zassert_true(remappr_personality_adapter_key(10, false));
	zassert_equal(s.count, 2);
	zassert_false(s.last.pressed);
}

ZTEST(personality_adapter, test_action_binding_pointer_routed)
{
	struct spy s;

	setup_bindings_keyboard(&s);
	zassert_true(remappr_personality_adapter_key(11, true));
	zassert_equal(s.count, 1);
	zassert_equal(s.last.kind, REMAPPR_ACT_POINTER);
	zassert_equal(s.last.u.pointer.code, REMAPPR_MBTN_LEFT);
}

ZTEST(personality_adapter, test_action_binding_unbound_position_ignored)
{
	struct spy s;

	setup_bindings_keyboard(&s);
	zassert_false(remappr_personality_adapter_key(99, true));
	zassert_equal(s.count, 0);
}

ZTEST(personality_adapter, test_action_binding_refused_is_not_handled)
{
	struct spy s;

	/* This mouse cannot emit a keyboard or a consumer action: the binding
	 * matches but resolves UNSUPPORTED, so nothing is routed and the key is
	 * reported unhandled (it keeps its own function). */
	setup_engine(REMAPPR_PERSONALITY_MOUSE_NODE, &s);
	ab[0] = (struct remappr_action_binding){
		.position = 10, .action = remappr_action_keyboard(0x04, 0) };
	ab[1] = (struct remappr_action_binding){
		.position = 11, .action = remappr_action_consumer(0x00E9) };
	remappr_personality_adapter_set_action_bindings(ab, 2);
	zassert_false(remappr_personality_adapter_key(10, true));
	zassert_false(remappr_personality_adapter_key(11, true));
	zassert_equal(s.count, 0);
}

ZTEST(personality_adapter, test_action_binding_clear)
{
	struct spy s;

	setup_bindings_keyboard(&s);
	remappr_personality_adapter_set_action_bindings(NULL, 0);
	zassert_false(remappr_personality_adapter_key(10, true));
	zassert_equal(s.count, 0);
}

#define RC_VOL_UP   0x00E9
#define RC_VOL_DOWN 0x00EA

ZTEST(personality_adapter, test_consumer_binding_last_press_owns)
{
	struct spy s;

	setup_engine(REMAPPR_PERSONALITY_KEYBOARD_NODE, &s);
	ab[0] = (struct remappr_action_binding){
		.position = 10, .action = remappr_action_consumer(RC_VOL_UP) };
	ab[1] = (struct remappr_action_binding){
		.position = 11, .action = remappr_action_consumer(RC_VOL_DOWN) };
	remappr_personality_adapter_set_action_bindings(ab, 2);

	remappr_personality_adapter_key(10, true);
	remappr_personality_adapter_key(11, true);
	zassert_equal(s.last.u.consumer.usage, RC_VOL_DOWN);

	remappr_personality_adapter_key(10, false);
	zassert_true(s.last.pressed, "a non-owner release cleared the usage");
	zassert_equal(s.last.u.consumer.usage, RC_VOL_DOWN);

	remappr_personality_adapter_key(11, false);
	zassert_false(s.last.pressed);
	remappr_personality_adapter_set_action_bindings(NULL, 0);
}

/* A position may carry a keymap behavior and a §F binding at once. */
ZTEST(personality_adapter, test_consumer_binding_and_keymap_on_one_position)
{
	struct spy s;

	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_BH_CONSUMER);
	setup_engine(REMAPPR_PERSONALITY_KEYBOARD_NODE, &s);
	cells[POS_OUTPUT] = (struct remappr_behavior){
		.type = REMAPPR_BH_CONSUMER, .tap = RC_VOL_DOWN };
	ab[0] = (struct remappr_action_binding){
		.position = POS_OUTPUT, .action = remappr_action_consumer(RC_VOL_UP) };
	remappr_personality_adapter_set_action_bindings(ab, 1);

	remappr_personality_adapter_key(POS_OUTPUT, true);
	remappr_engine_key(&engine, POS_OUTPUT, true, 0U);
	zassert_equal(s.last.u.consumer.usage, RC_VOL_DOWN);

	remappr_engine_key(&engine, POS_OUTPUT, false, 10000U);
	zassert_false(s.last.pressed, "the owner's release did not clear the usage");

	const int count = s.count;

	remappr_personality_adapter_key(POS_OUTPUT, false);
	zassert_equal(s.count, count, "the binding's release reached the host");
	remappr_personality_adapter_set_action_bindings(NULL, 0);
}

ZTEST_SUITE(personality_adapter, NULL, NULL, NULL, NULL, NULL);
