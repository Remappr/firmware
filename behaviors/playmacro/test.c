/*
 * &playmacro: a press replays what its slot recorded.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_playmacro_replays_slot)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_MACRO_RECORD});
	press(0, MS(0));
	release(0, MS(5));
	press(1, MS(10));
	release(1, MS(15));
	press(0, MS(20));
	release(0, MS(25));

	pkg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MACRO_PLAY};
	uint16_t before = cap_count();
	bool replayed = false;

	press(0, MS(30));
	release(0, MS(35));
	for (uint16_t i = before; i < cap_count(); i++) {
		replayed = replayed || cap_has_key(i, U_X);
	}
	zassert_true(replayed);
	zassert_true(pkg_report_empty());
}

ZTEST(behavior_packages, test_playmacro_empty_slot_does_nothing)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_MACRO_PLAY});
	press(0, MS(0));
	release(0, MS(5));
	zassert_false(cap_key_ever(U_X));
	zassert_true(pkg_report_empty());
}
