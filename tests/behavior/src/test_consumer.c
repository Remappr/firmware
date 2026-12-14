/*
 * Consumer-control (media key) suite: REMAPPR_BH_CONSUMER asserts a Consumer-
 * page usage on press and 0 on release through the engine's consumer callback,
 * mirroring REMAPPR_BH_MOUSE's two-edge handling. No callback => no-op.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* Consumer-page (0x0C) usages, mirroring dt-bindings RC_*. */
#define RC_VOL_UP   0x00E9
#define RC_VOL_DOWN 0x00EA

#define CONS_CAP 16
static uint16_t g_cons[CONS_CAP];
static uint8_t g_cons_count;

static void cons_cb(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	if (g_cons_count < CONS_CAP) {
		g_cons[g_cons_count++] = usage;
	}
}

/* pos0 = consumer(VolUp), pos1 = consumer(VolDown), pos2 = plain key A. */
static struct remappr_behavior co_cells[3];
static struct remappr_keymap co_km;

static void build_consumer(bool with_cb)
{
	memset(co_cells, 0, sizeof(co_cells));
	co_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_CONSUMER,
						.tap = RC_VOL_UP};
	co_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_CONSUMER,
						.tap = RC_VOL_DOWN};
	co_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	co_km = (struct remappr_keymap){
		.cells = co_cells, .num_layers = 1, .num_positions = 3,
		.default_tapping_term_ms = 200,
	};
	g_cons_count = 0;
	eng_start(&co_km);
	if (with_cb) {
		remappr_engine_set_consumer_cb(&g_eng, cons_cb, NULL);
	}
}

ZTEST(consumer, test_press_release_edges)
{
	build_consumer(true);

	press(0, MS(0));
	zassert_equal(g_cons_count, 1, "press fires once");
	zassert_equal(g_cons[0], RC_VOL_UP, "press asserts the usage");

	release(0, MS(10));
	zassert_equal(g_cons_count, 2, "release fires once");
	zassert_equal(g_cons[1], 0, "release sends usage 0");
}

ZTEST(consumer, test_distinct_usages)
{
	build_consumer(true);

	press(1, MS(0)); /* VolDown */
	release(1, MS(10));
	zassert_equal(g_cons_count, 2);
	zassert_equal(g_cons[0], RC_VOL_DOWN, "VolDown asserted on press");
	zassert_equal(g_cons[1], 0, "release clears");
}

ZTEST(consumer, test_no_callback_no_crash)
{
	build_consumer(false); /* no callback registered */

	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(g_cons_count, 0, "no callback => nothing captured");
}

ZTEST(consumer, test_plain_key_does_not_fire_consumer)
{
	build_consumer(true);

	press(2, MS(0)); /* plain key A */
	release(2, MS(10));
	zassert_equal(g_cons_count, 0, "a keyboard key must not hit the consumer sink");
	/* And A still reaches the keyboard report. */
	zassert_true(cap_key_ever(U_A), "plain key A still types");
}

ZTEST(consumer, test_owner_release_does_not_refire_older)
{
	build_consumer(true);

	press(0, MS(0));  /* VolUp */
	press(1, MS(5));  /* VolDown, the owner */
	zassert_equal(g_cons[g_cons_count - 1], RC_VOL_DOWN);

	release(1, MS(10));
	zassert_equal(g_cons_count, 3, "the older usage was sent again");
	zassert_equal(g_cons[2], 0);

	release(0, MS(20));
	zassert_equal(g_cons_count, 3, "a non-owner release reached the host");
}

ZTEST(consumer, test_older_release_keeps_newest)
{
	build_consumer(true);

	press(0, MS(0));
	press(1, MS(5));
	release(0, MS(10));
	zassert_equal(g_cons_count, 2, "the host value did not change");

	release(1, MS(20));
	zassert_equal(g_cons_count, 3);
	zassert_equal(g_cons[2], 0);
}

ZTEST(consumer, test_same_usage_on_two_positions)
{
	build_consumer(true);
	co_cells[1].tap = RC_VOL_UP;

	press(0, MS(0));
	press(1, MS(5));
	release(0, MS(10));
	zassert_equal(g_cons[g_cons_count - 1], RC_VOL_UP, "pos1 still holds it");

	release(1, MS(20));
	zassert_equal(g_cons[g_cons_count - 1], 0);
}

ZTEST(consumer, test_quiesce_releases_once)
{
	build_consumer(true);

	press(0, MS(0));
	press(1, MS(5));
	g_cons_count = 0;

	remappr_engine_quiesce(&g_eng);
	zassert_equal(g_cons_count, 1, "a held usage was re-asserted during release-all");
	zassert_equal(g_cons[0], 0);
}

ZTEST_SUITE(consumer, NULL, NULL, NULL, NULL, NULL);
