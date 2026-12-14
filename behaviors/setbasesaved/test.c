/*
 * &setbasesaved: changes the base layer and asks the app to save it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static uint8_t saved_layer;

static void on_save(void *user, uint8_t layer)
{
	(void)user;
	saved_layer = layer;
}

ZTEST(behavior_packages, test_setbasesaved_persists)
{
	saved_layer = 0xFF;
	pkg_start_layers((struct remappr_behavior){.type = REMAPPR_BH_TO_SAVED, .hold = 1});
	remappr_engine_set_base_persist_cb(&g_eng, on_save, NULL);
	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(g_eng.base_layer, 1);
	zassert_equal(saved_layer, 1);
}
