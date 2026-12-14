/*
 * &tunetapterm: a shorter term makes the next hold resolve sooner.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_tunetapterm_shortens_term)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_TUNE_TERM, .tap = 50});
	pkg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_MOD_TAP,
						 .hold = 0x02, .tap = U_X};
	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(100));
	tick(MS(160)); /* past the 50 ms override, before the 200 ms default */
	zassert_equal(cap_mods(cap_count() - 1), 0x02);
	release(1, MS(170));
	zassert_true(pkg_report_empty());
}
