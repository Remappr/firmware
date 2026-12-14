/*
 * Helpers for the test.c in each behavior package: position 0 holds the behavior
 * under test and position 1 a plain X key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_TEST_PACKAGE_TEST_H_
#define REMAPPR_TEST_PACKAGE_TEST_H_

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior pkg_cells[4];
static struct remappr_keymap pkg_km;

static inline void pkg_start(struct remappr_behavior cell)
{
	pkg_cells[0] = cell;
	pkg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_X};
	pkg_km = (struct remappr_keymap){
		.cells = pkg_cells, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&pkg_km);
}

/* Two layers: L0 = [cell, X], L1 = [pass, B]. */
static inline void pkg_start_layers(struct remappr_behavior cell)
{
	pkg_cells[0] = cell;
	pkg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_X};
	pkg_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	pkg_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	pkg_km = (struct remappr_keymap){
		.cells = pkg_cells, .num_layers = 2, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&pkg_km);
}

static inline bool pkg_report_empty(void)
{
	const uint8_t *report = cap_last();

	for (size_t i = 0; i < REMAPPR_KBD_NKRO_LEN; i++) {
		if (report[i] != 0U) {
			return false;
		}
	}
	return true;
}

#endif /* REMAPPR_TEST_PACKAGE_TEST_H_ */
