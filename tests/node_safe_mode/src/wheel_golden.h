/*
 * What the host got from the script in test_node_inputs.c while an encoder on a
 * mouse could only be its wheel: recorded on that code (2002bb4d), never edited.
 * A line is ms, then m buttons x y wheel horizontal-wheel, or g buttons.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

/* The built-in settings: no keymap, a keymap, and in recovery. */
#define WHEEL_GOLDEN \
	"0 m 0 0 0 1 0\n" \
	"20 m 0 0 0 -1 0\n" \
	"40 m 0 0 0 3 0\n" \
	"60 m 0 0 0 -5 0\n" \
	"80 m 0 0 0 0 1\n" \
	"100 m 0 0 0 0 -2\n" \
	"120 m 0 0 0 127 0\n" \
	"140 m 0 5 -3 127 0\n" \
	"140 m 0 0 0 47 0\n" \
	"140 m 1 0 0 0 0\n" \
	"140 m 1 0 0 0 -1\n" \
	"140 m 1 0 0 2 0\n" \
	"140 m 0 0 0 0 0\n" \
	"140 m 0 1 1 0 0\n" \
	"160 m 0 7 0 2 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 1 0\n" \
	"180 m 0 0 0 4 0\n" \
	"180 m 0 0 0 0 3\n" \
	"200 m 1 0 0 0 0\n" \
	"220 m 0 0 0 0 0\n"

/* Scroll divisor 2, the vertical wheel inverted. */
#define WHEEL_SETTINGS_GOLDEN \
	"40 m 0 0 0 -1 0\n" \
	"60 m 0 0 0 2 0\n" \
	"120 m 0 0 0 -128 0\n" \
	"140 m 0 5 -3 -22 0\n" \
	"140 m 1 0 0 0 0\n" \
	"140 m 1 0 0 0 -1\n" \
	"140 m 1 0 0 -1 0\n" \
	"140 m 0 0 0 0 0\n" \
	"140 m 0 1 1 0 0\n" \
	"160 m 0 7 0 -1 0\n" \
	"180 m 0 0 0 -1 0\n" \
	"180 m 0 0 0 -1 0\n" \
	"180 m 0 0 0 -1 0\n" \
	"180 m 0 0 0 -1 0\n" \
	"180 m 0 0 0 -1 0\n" \
	"180 m 0 0 0 -1 0\n" \
	"180 m 0 0 0 -1 0\n" \
	"180 m 0 0 0 -2 0\n" \
	"180 m 0 0 0 0 1\n" \
	"200 m 1 0 0 0 0\n" \
	"220 m 0 0 0 0 0\n"

/* At a set report rate of 125 Hz. */
#define WHEEL_125HZ_GOLDEN \
	"0 m 0 0 0 1 0\n" \
	"20 m 0 0 0 -1 0\n" \
	"40 m 0 0 0 3 0\n" \
	"60 m 0 0 0 -5 0\n" \
	"80 m 0 0 0 0 1\n" \
	"100 m 0 0 0 0 -2\n" \
	"120 m 0 0 0 127 0\n" \
	"140 m 0 5 -3 127 0\n" \
	"148 m 0 1 1 49 -1\n" \
	"160 m 0 7 0 2 0\n" \
	"180 m 0 0 0 1 0\n" \
	"188 m 0 0 0 17 3\n" \
	"200 m 1 0 0 0 0\n" \
	"220 m 0 0 0 0 0\n"

/* A joystick: its button only. */
#define JOYSTICK_GOLDEN \
	"200 g 1\n" \
	"220 g 0\n"
