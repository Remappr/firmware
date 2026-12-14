/*
 * &macro: a press plays the macro its cell names.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static const struct remappr_macro_step steps[] = {
	{.op = REMAPPR_MACRO_TAP, .arg = U_A},
};
static const struct remappr_macro macros[] = {
	{.steps = steps, .num_steps = ARRAY_SIZE(steps)},
};

static void start(uint16_t index)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_MACRO, .tap = index});
	pkg_km.macros = macros;
	pkg_km.num_macros = ARRAY_SIZE(macros);
}

ZTEST(behavior_packages, test_macro_plays)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	start(0);
	press(0, MS(0));
	release(0, MS(10));
	zassert_true(cap_key_ever(U_A));
	zassert_true(pkg_report_empty());
}

ZTEST(behavior_packages, test_macro_bad_index_does_nothing)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	start(1);
	press(0, MS(0));
	release(0, MS(10));
	zassert_false(cap_key_ever(U_A));
	zassert_true(pkg_report_empty());
}
