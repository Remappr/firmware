/*
 * Store gates (audit 2026-11 E #27, #30) on native_sim: the keyboard accepts
 * only a keyboard config with a keymap, and every image checks the shared
 * tables (TBL_RADIO, TBL_MOUSE, TBL_ACTION_BINDING) by the same rules at its
 * own pool sizes.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/radio_settings.h>

#include "blob_builder.h"

static struct bb b;

/* A one-key keymap, plus TBL_PERSONALITY when @p personality >= 0. */
static void keymap_blob(int personality)
{
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	if (personality >= 0) {
		bb_personality(&b, (uint8_t)personality);
	}
	bb_layer(&b, 1, 1, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, binds, 1);
}

static int keyboard_check(void)
{
	bb_finalize(&b, 2, 1, 1);
	return remappr_config_check_keyboard(b.buf, b.len);
}

ZTEST(config_check, test_keyboard_accepts_its_own_and_legacy)
{
	keymap_blob(REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_equal(keyboard_check(), REMAPPR_CONFIG_OK, "declared keyboard");

	keymap_blob(-1);
	zassert_equal(keyboard_check(), REMAPPR_CONFIG_OK,
		      "no TBL_PERSONALITY: a legacy or seeded keyboard config");

	keymap_blob(REMAPPR_PERSONALITY_UNKNOWN);
	zassert_equal(keyboard_check(), REMAPPR_CONFIG_OK, "explicit unknown");
}

ZTEST(config_check, test_keyboard_refuses_other_devices)
{
	const uint8_t others[] = {
		REMAPPR_PERSONALITY_MOUSE_NODE, REMAPPR_PERSONALITY_DONGLE,
		REMAPPR_PERSONALITY_JOYSTICK_NODE, REMAPPR_PERSONALITY_RECOVERY,
		15, /* a personality this firmware does not know */
	};

	for (size_t i = 0; i < ARRAY_SIZE(others); i++) {
		keymap_blob(others[i]);
		zassert_equal(keyboard_check(), REMAPPR_CONFIG_ERR_DEVICE,
			      "personality %u refused", others[i]);
	}
}

ZTEST(config_check, test_keyboard_refuses_keymap_less)
{
	/* A mouse-style config: personality keyboard, but no keymap at all. */
	bb_init(&b);
	bb_personality(&b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_mouse(&b, 1600, 0, 0, NULL, 0);
	zassert_equal(keyboard_check(), REMAPPR_CONFIG_ERR_MISSING, "no keymap");

	/* LAYER without BINDING. */
	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	zassert_equal(keyboard_check(), REMAPPR_CONFIG_ERR_MISSING, "no binding");
}

ZTEST(config_check, test_keyboard_refuses_malformed_personality)
{
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_PERSONALITY, 9); /* unknown version */
	bb_put8(&b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_table_end(&b);
	bb_layer(&b, 1, 1, 200, 0);
	zassert_equal(keyboard_check(), REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* ---- shared tables ------------------------------------------------------ */

static const struct remappr_config_shared_rules all_rules = {
	.tables = REMAPPR_SHARED_TBL_RADIO | REMAPPR_SHARED_TBL_MOUSE |
		  REMAPPR_SHARED_TBL_ACTIONS,
	.accel_points = 2,
	.action_cap = 2,
	.action_positions = 8,
};

static int shared_check(const struct remappr_config_shared_rules *r)
{
	bb_finalize(&b, 2, 1, 1);
	return remappr_config_check_shared(b.buf, b.len, r);
}

/* The shared checks this build has (CONFIG_REMAPPR_CONFIG_CHECK_*). */
#define BUILT_TABLES                                                            \
	((IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_RADIO) ? REMAPPR_SHARED_TBL_RADIO : 0U) | \
	 (IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_MOUSE) ? REMAPPR_SHARED_TBL_MOUSE : 0U) | \
	 (IS_ENABLED(CONFIG_REMAPPR_CONFIG_CHECK_ACTIONS) ? REMAPPR_SHARED_TBL_ACTIONS : 0U))

/* The table checks below need every check built in. */
static void need_all_checks(void)
{
	if (BUILT_TABLES != all_rules.tables) {
		ztest_test_skip();
	}
}

/* A build without a check refuses an image that asks for it, whatever the
 * blob holds (fail closed), and still runs the checks it has. */
ZTEST(config_check, test_shared_built_out_check_fails_closed)
{
	const struct remappr_config_shared_rules built = {
		.tables = BUILT_TABLES, .accel_points = 2, .action_cap = 2,
	};

	if (BUILT_TABLES == all_rules.tables) {
		ztest_test_skip();
	}
	keymap_blob(-1);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_ERR_CAPABILITY,
		      "asks for a check this build has not");
	zassert_equal(shared_check(&built), REMAPPR_CONFIG_OK,
		      "the checks it has still pass an absent table");
}

ZTEST(config_check, test_shared_absent_tables_pass)
{
	need_all_checks();
	keymap_blob(-1);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_OK);
}

ZTEST(config_check, test_shared_good_tables_pass)
{
	need_all_checks();
	static const uint16_t accel[] = {10, 150, 40, 300};
	const struct bb_radio r = {.set = REMAPPR_RADIO_SET_KEEPALIVE, .keepalive_ms = 30};

	bb_init(&b);
	bb_radio(&b, &r);
	bb_mouse(&b, 1600, 0, 0, accel, 2);
	bb_actions_begin(&b, 2, 8);
	bb_action(&b, 0, REMAPPR_ACT_POINTER, 0, 0, 0);
	bb_action(&b, 7, REMAPPR_ACT_POINTER, 0, 0, 0);
	bb_actions_end(&b);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_OK);
}

ZTEST(config_check, test_shared_bad_radio_refused_where_read)
{
	need_all_checks();
	/* A keepalive out of range: the radio decoder refuses it. */
	const struct bb_radio r = {.set = REMAPPR_RADIO_SET_KEEPALIVE, .keepalive_ms = 0xFFFF};
	const struct remappr_config_shared_rules no_radio = {
		.tables = REMAPPR_SHARED_TBL_MOUSE,
	};

	bb_init(&b);
	bb_radio(&b, &r);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_ERR_BOUNDS,
		      "an image with a radio refuses it");
	zassert_equal(shared_check(&no_radio), REMAPPR_CONFIG_OK,
		      "an image without one does not read it");
}

ZTEST(config_check, test_shared_accel_over_pool_refused)
{
	need_all_checks();
	static const uint16_t accel[] = {10, 150, 40, 300, 80, 400};

	bb_init(&b);
	bb_mouse(&b, 1600, 0, 0, accel, 3);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_ERR_BOUNDS,
		      "three points into a pool of two");
}

ZTEST(config_check, test_shared_actions_over_pool_refused)
{
	need_all_checks();
	bb_init(&b);
	bb_actions_begin(&b, 3, 8);
	bb_action(&b, 0, REMAPPR_ACT_POINTER, 0, 0, 0);
	bb_action(&b, 1, REMAPPR_ACT_POINTER, 0, 0, 0);
	bb_action(&b, 2, REMAPPR_ACT_POINTER, 0, 0, 0);
	bb_actions_end(&b);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(config_check, test_shared_action_past_image_positions_refused)
{
	need_all_checks();
	/* Inside the table's own space (16) but past the image's eight. */
	bb_init(&b);
	bb_actions_begin(&b, 1, 16);
	bb_action(&b, 9, REMAPPR_ACT_POINTER, 0, 0, 0);
	bb_actions_end(&b);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_ERR_BOUNDS);

	const struct remappr_config_shared_rules any = {
		.tables = REMAPPR_SHARED_TBL_ACTIONS, .action_cap = 4,
	};

	zassert_equal(shared_check(&any), REMAPPR_CONFIG_OK, "0 = any position");
}

ZTEST(config_check, test_shared_action_past_table_space_refused)
{
	need_all_checks();
	bb_init(&b);
	bb_actions_begin(&b, 1, 4);
	bb_action(&b, 5, REMAPPR_ACT_POINTER, 0, 0, 0);
	bb_actions_end(&b);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_ERR_REFERENCE);
}

ZTEST(config_check, test_shared_action_bad_frame_refused)
{
	need_all_checks();
	/* Two records declared, one written. */
	bb_init(&b);
	bb_actions_begin(&b, 2, 8);
	bb_action(&b, 0, REMAPPR_ACT_POINTER, 0, 0, 0);
	bb_actions_end(&b);
	zassert_equal(shared_check(&all_rules), REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

/* ---- &peripheral kinds (E #34) ------------------------------------------ */

#define HAPTIC_ONLY BIT(REMAPPR_PERIPH_HAPTIC)

/* A keymap whose behavior 1 (TBL_BEHAVIOR) or sub 0 (TBL_SUBS) is a peripheral
 * verb of @p kind. */
static void peripheral_blob(uint8_t kind, bool in_subs)
{
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_behaviors_begin(&b, 2);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
	bb_behavior(&b, in_subs ? REMAPPR_BH_KEY : REMAPPR_BH_PERIPHERAL, 0, 0, kind,
		    1, 0, 0, 0);
	bb_behaviors_end(&b);
	if (in_subs) {
		bb_subs_begin(&b, 1);
		bb_behavior(&b, REMAPPR_BH_PERIPHERAL, 0, 0, kind, 1, 0, 0, 0);
		bb_subs_end(&b);
	}
	bb_bindings(&b, binds, 1);
	bb_finalize(&b, 2, 1, 1);
}

ZTEST(config_check, test_peripheral_driven_kind_passes)
{
	peripheral_blob(REMAPPR_PERIPH_HAPTIC, false);
	zassert_equal(remappr_config_check_peripherals(b.buf, b.len, HAPTIC_ONLY),
		      REMAPPR_CONFIG_OK, "&haptic on a build with the haptic service");

	keymap_blob(-1);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_check_peripherals(b.buf, b.len, 0U), REMAPPR_CONFIG_OK,
		      "no peripheral key: nothing to refuse");
}

ZTEST(config_check, test_peripheral_driverless_kinds_refused)
{
	const uint8_t driverless[] = {
		REMAPPR_PERIPH_ENCODER, REMAPPR_PERIPH_DIPSWITCH, REMAPPR_PERIPH_AUDIO,
		REMAPPR_PERIPH_JOYSTICK, REMAPPR_PERIPH_MIDI, REMAPPR_PERIPH_STENO,
		REMAPPR_PERIPH_SEQUENCER, REMAPPR_PERIPH_WPM, REMAPPR_PERIPH_RAWHID,
		200, /* a kind this firmware does not know */
	};

	for (size_t i = 0; i < ARRAY_SIZE(driverless); i++) {
		peripheral_blob(driverless[i], false);
		zassert_equal(remappr_config_check_peripherals(b.buf, b.len, HAPTIC_ONLY),
			      REMAPPR_CONFIG_ERR_CAPABILITY, "kind %u refused",
			      driverless[i]);
	}
}

ZTEST(config_check, test_peripheral_haptic_refused_without_service)
{
	peripheral_blob(REMAPPR_PERIPH_HAPTIC, false);
	zassert_equal(remappr_config_check_peripherals(b.buf, b.len, 0U),
		      REMAPPR_CONFIG_ERR_CAPABILITY, "no haptic service: no driver");
}

ZTEST(config_check, test_peripheral_in_composite_subs_refused)
{
	peripheral_blob(REMAPPR_PERIPH_MIDI, true);
	zassert_equal(remappr_config_check_peripherals(b.buf, b.len, HAPTIC_ONLY),
		      REMAPPR_CONFIG_ERR_CAPABILITY, "a composite's sub is checked too");

	peripheral_blob(REMAPPR_PERIPH_HAPTIC, true);
	zassert_equal(remappr_config_check_peripherals(b.buf, b.len, HAPTIC_ONLY),
		      REMAPPR_CONFIG_OK);
}

/* The same walk for another behavior's verbs: only its own records count. */
ZTEST(config_check, test_verbs_of_one_behavior)
{
	peripheral_blob(REMAPPR_PERIPH_HAPTIC, false);
	zassert_equal(remappr_config_check_verbs(b.buf, b.len, REMAPPR_BH_SYSTEM, 0U),
		      REMAPPR_CONFIG_OK, "no &system record");
	zassert_equal(remappr_config_check_verbs(b.buf, b.len, REMAPPR_BH_PERIPHERAL, 0U),
		      REMAPPR_CONFIG_ERR_CAPABILITY);
}

ZTEST(config_check, test_peripheral_bad_frame_refused)
{
	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_behaviors_begin(&b, 3); /* three declared, one written */
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_check_peripherals(b.buf, b.len, HAPTIC_ONLY),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST_SUITE(config_check, NULL, NULL, NULL, NULL, NULL);
