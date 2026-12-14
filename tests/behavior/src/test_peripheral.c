/*
 * Peripheral-verb suite (§5.2-J). REMAPPR_BH_PERIPHERAL forwards (kind, code) to
 * the peripheral sink on press — the dispatch path behind &haptic / &audio /
 * &joystick / &midi / … The actual device drivers are app-side / HW-gated.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static int g_calls;
static int g_kind;
static uint16_t g_code;

static void periph_cb(void *user, enum remappr_peripheral_kind kind, uint16_t code)
{
	(void)user;
	g_calls++;
	g_kind = (int)kind;
	g_code = code;
}

static struct remappr_behavior pe_cells[2];
static struct remappr_keymap pe_km;

static void build_peripheral(void)
{
	memset(pe_cells, 0, sizeof(pe_cells));
	pe_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_PERIPHERAL,
						.tap = REMAPPR_PERIPH_HAPTIC,
						.hold = 5};
	pe_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_PERIPHERAL,
						.tap = REMAPPR_PERIPH_WPM,
						.hold = 0};
	pe_km = (struct remappr_keymap){
		.cells = pe_cells, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	g_calls = 0;
	g_kind = -1;
	g_code = 0xFFFF;
	eng_start(&pe_km);
	remappr_engine_set_peripheral_cb(&g_eng, periph_cb, NULL);
}

ZTEST(peripheral, test_peripheral_forwards_kind_and_code)
{
	build_peripheral();

	press(0, MS(0)); /* &haptic 5 */
	zassert_equal(g_calls, 1, "fired on press");
	zassert_equal(g_kind, REMAPPR_PERIPH_HAPTIC, "kind forwarded");
	zassert_equal(g_code, 5, "code forwarded");
	release(0, MS(10));

	press(1, MS(20)); /* &wpm (no arg) */
	zassert_equal(g_calls, 2, "fired again");
	zassert_equal(g_kind, REMAPPR_PERIPH_WPM, "second kind");
	zassert_equal(g_code, 0, "no-arg code is 0");
	release(1, MS(30));
}

ZTEST_SUITE(peripheral, NULL, NULL, NULL, NULL, NULL);
