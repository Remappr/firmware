/*
 * System-control suite: REMAPPR_BH_SYS_CTRL asserts a Generic-Desktop System
 * Control usage (power/sleep/wake) on press and 0 on release through the engine's
 * system-control callback, mirroring REMAPPR_BH_CONSUMER's two-edge handling.
 * No callback => no-op.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* Generic-Desktop (0x01) System Control usages, mirroring dt-bindings RSC_*. */
#define RSC_POWER 0x0081
#define RSC_SLEEP 0x0082

#define SC_CAP 16
static uint16_t g_sc[SC_CAP];
static uint8_t g_sc_count;

static void sc_cb(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	if (g_sc_count < SC_CAP) {
		g_sc[g_sc_count++] = usage;
	}
}

/* pos0 = syscontrol(Power), pos1 = syscontrol(Sleep), pos2 = plain key A. */
static struct remappr_behavior sc_cells[3];
static struct remappr_keymap sc_km;

static void build_sysctrl(bool with_cb)
{
	memset(sc_cells, 0, sizeof(sc_cells));
	sc_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_SYS_CTRL,
						.tap = RSC_POWER};
	sc_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_SYS_CTRL,
						.tap = RSC_SLEEP};
	sc_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	sc_km = (struct remappr_keymap){
		.cells = sc_cells, .num_layers = 1, .num_positions = 3,
		.default_tapping_term_ms = 200,
	};
	g_sc_count = 0;
	eng_start(&sc_km);
	if (with_cb) {
		remappr_engine_set_sysctrl_cb(&g_eng, sc_cb, NULL);
	}
}

ZTEST(sysctrl, test_press_release_edges)
{
	build_sysctrl(true);

	press(0, MS(0));
	zassert_equal(g_sc_count, 1, "press fires once");
	zassert_equal(g_sc[0], RSC_POWER, "press asserts the usage");

	release(0, MS(10));
	zassert_equal(g_sc_count, 2, "release fires once");
	zassert_equal(g_sc[1], 0, "release sends usage 0");
}

ZTEST(sysctrl, test_distinct_usages)
{
	build_sysctrl(true);

	press(1, MS(0)); /* Sleep */
	release(1, MS(10));
	zassert_equal(g_sc_count, 2);
	zassert_equal(g_sc[0], RSC_SLEEP, "Sleep asserted on press");
	zassert_equal(g_sc[1], 0, "release clears");
}

ZTEST(sysctrl, test_no_callback_no_crash)
{
	build_sysctrl(false); /* no callback registered */

	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(g_sc_count, 0, "no callback => nothing captured");
}

ZTEST(sysctrl, test_plain_key_does_not_fire_sysctrl)
{
	build_sysctrl(true);

	press(2, MS(0)); /* plain key A */
	release(2, MS(10));
	zassert_equal(g_sc_count, 0, "a keyboard key must not hit the sysctrl sink");
	/* And A still reaches the keyboard report. */
	zassert_true(cap_key_ever(U_A), "plain key A still types");
}

ZTEST(sysctrl, test_owner_release_does_not_refire_older)
{
	build_sysctrl(true);

	press(0, MS(0));  /* Power */
	press(1, MS(5));  /* Sleep, the owner */
	release(1, MS(10));
	zassert_equal(g_sc_count, 3, "Power was asserted a second time");
	zassert_equal(g_sc[2], 0);

	release(0, MS(20));
	zassert_equal(g_sc_count, 3, "a non-owner release reached the host");
}

ZTEST(sysctrl, test_older_release_keeps_newest)
{
	build_sysctrl(true);

	press(0, MS(0));
	press(1, MS(5));
	release(0, MS(10));
	zassert_equal(g_sc_count, 2, "the host value did not change");
}

ZTEST(sysctrl, test_quiesce_releases_once)
{
	build_sysctrl(true);

	press(0, MS(0));
	press(1, MS(5));
	g_sc_count = 0;

	remappr_engine_quiesce(&g_eng);
	zassert_equal(g_sc_count, 1, "a held usage was re-asserted during release-all");
	zassert_equal(g_sc[0], 0);
}

ZTEST_SUITE(sysctrl, NULL, NULL, NULL, NULL, NULL);
