/*
 * Remappr joystick — integer square root for the radial math (axis.c,
 * calib.c). Private to lib/joystick.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — one static inline helper shared by two lib files, nothing to abstract.

#ifndef REMAPPR_JOY_ISQRT_H_
#define REMAPPR_JOY_ISQRT_H_

#include <stdint.h>

/* floor(sqrt(v)), bit by bit. */
static inline uint32_t joy_isqrt(uint32_t v)
{
	uint32_t root = 0U;
	uint32_t bit = 1UL << 30;

	while (bit > v) {
		bit >>= 2;
	}
	while (bit != 0U) {
		if (v >= root + bit) {
			v -= root + bit;
			root = (root >> 1) + bit;
		} else {
			root >>= 1;
		}
		bit >>= 2;
	}
	return root;
}

#endif /* REMAPPR_JOY_ISQRT_H_ */
