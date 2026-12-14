/*
 * Mouse DPI stages and sniper (lib/mouse dpi.c, input-layout plan §3) on
 * native_sim: the stage steps, DPI_SET, a held sniper and how a button's
 * choice stands over the base DPI.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/ztest.h>

#include <remappr/action.h>
#include <remappr/mouse.h>

static const uint16_t three[] = {400, 800, 1600};
static struct remappr_mouse_dpi d;

static void press(uint8_t action, uint16_t value)
{
	(void)remappr_mouse_dpi_action(&d, action, value, true);
}

ZTEST(mouse_dpi, test_base_applies_until_a_button_chooses)
{
	remappr_mouse_dpi_init(&d, three, 3, 1);
	zassert_equal(remappr_mouse_dpi_in_force(&d, 1000), 1000);

	zassert_true(remappr_mouse_dpi_action(&d, REMAPPR_DEV_DPI_UP, 0, true));
	zassert_equal(remappr_mouse_dpi_in_force(&d, 1000), 1600);

	remappr_mouse_dpi_forget(&d);
	zassert_equal(remappr_mouse_dpi_in_force(&d, 1000), 1000, "the app set it");
}

ZTEST(mouse_dpi, test_cycle_wraps)
{
	remappr_mouse_dpi_init(&d, three, 3, 1);
	press(REMAPPR_DEV_DPI_CYCLE, 0);
	zassert_equal(remappr_mouse_dpi_in_force(&d, 0), 1600);
	press(REMAPPR_DEV_DPI_CYCLE, 0);
	zassert_equal(remappr_mouse_dpi_in_force(&d, 0), 400);
	zassert_equal(d.stage, 0);
}

ZTEST(mouse_dpi, test_up_and_down_stop_at_the_ends)
{
	remappr_mouse_dpi_init(&d, three, 3, 2);
	press(REMAPPR_DEV_DPI_UP, 0);
	zassert_equal(remappr_mouse_dpi_in_force(&d, 0), 1600);
	press(REMAPPR_DEV_DPI_DOWN, 0);
	press(REMAPPR_DEV_DPI_DOWN, 0);
	press(REMAPPR_DEV_DPI_DOWN, 0);
	zassert_equal(remappr_mouse_dpi_in_force(&d, 0), 400);
}

ZTEST(mouse_dpi, test_steps_need_stages)
{
	remappr_mouse_dpi_init(&d, NULL, 0, 0);
	zassert_false(remappr_mouse_dpi_action(&d, REMAPPR_DEV_DPI_CYCLE, 0, true));
	zassert_false(remappr_mouse_dpi_action(&d, REMAPPR_DEV_DPI_UP, 0, true));
	zassert_equal(remappr_mouse_dpi_in_force(&d, 800), 800);

	/* DPI_SET needs no stages. */
	zassert_true(remappr_mouse_dpi_action(&d, REMAPPR_DEV_DPI_SET, 1200, true));
	zassert_equal(remappr_mouse_dpi_in_force(&d, 800), 1200);
}

ZTEST(mouse_dpi, test_sniper_holds_over_everything)
{
	remappr_mouse_dpi_init(&d, three, 3, 0);
	press(REMAPPR_DEV_DPI_CYCLE, 0);
	zassert_true(remappr_mouse_dpi_action(&d, REMAPPR_DEV_SNIPER, 200, true));
	zassert_equal(remappr_mouse_dpi_in_force(&d, 1000), 200);

	zassert_false(remappr_mouse_dpi_action(&d, REMAPPR_DEV_DPI_CYCLE, 0, false),
		      "a release of a step does nothing");
	zassert_true(remappr_mouse_dpi_action(&d, REMAPPR_DEV_SNIPER, 200, false));
	zassert_equal(remappr_mouse_dpi_in_force(&d, 1000), 800,
		      "back to the stage chosen before");
	zassert_false(remappr_mouse_dpi_action(&d, REMAPPR_DEV_SNIPER, 200, false),
		      "a second release changes nothing");
}

ZTEST(mouse_dpi, test_unknown_and_empty_actions_do_nothing)
{
	remappr_mouse_dpi_init(&d, three, 3, 0);
	zassert_false(remappr_mouse_dpi_action(&d, 0, 0, true));
	zassert_false(remappr_mouse_dpi_action(&d, 99, 0, true));
	zassert_false(remappr_mouse_dpi_action(&d, REMAPPR_DEV_DPI_SET, 0, true));
	zassert_false(remappr_mouse_dpi_action(&d, REMAPPR_DEV_SNIPER, 0, true));
	zassert_equal(remappr_mouse_dpi_in_force(&d, 900), 900);
}

ZTEST(mouse_dpi, test_init_clamps)
{
	static const uint16_t seven[] = {1, 2, 3, 4, 5, 6, 7};

	remappr_mouse_dpi_init(&d, seven, 7, 9);
	zassert_equal(d.count, REMAPPR_MOUSE_DPI_STAGES_MAX);
	zassert_equal(d.stage, 0, "a stage past the list starts at the first");
}

ZTEST_SUITE(mouse_dpi, NULL, NULL, NULL, NULL, NULL);
