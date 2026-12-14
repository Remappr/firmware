/*
 * Test helper: compare what a screen drew in a box against an expectation.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip test helper, one comparison loop

#ifndef TESTS_SCREEN_RENDER_CHECK_H_
#define TESTS_SCREEN_RENDER_CHECK_H_

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/canvas.h>
#include <remappr/display_part.h>

/* Panel A is 128 x 64 (app.overlay); every box below lies inside it. */
#define RC_W 128U
#define RC_H 64U

/* Let the redraw run, then check display @p d's box (@p x, @p y, @p w, @p h)
 * pixel for pixel against @p ref (same coordinates). */
static inline void rc_box_matches(uint8_t d, int x, int y, int w, int h,
				  const struct remappr_canvas *ref, const char *what)
{
	k_sleep(K_MSEC(20));

	struct remappr_canvas *cv = remappr_display_begin(d);

	zassert_not_null(cv, "%s: no canvas", what);
	for (int yy = y; yy < y + h; yy++) {
		for (int xx = x; xx < x + w; xx++) {
			const bool got = remappr_canvas_get(cv, xx, yy);
			const bool want = remappr_canvas_get(ref, xx, yy);

			if (got != want) {
				(void)remappr_display_end(d);
				zassert_unreachable("%s: pixel (%d,%d) is %d, want %d", what, xx,
						    yy, got, want);
			}
		}
	}
	(void)remappr_display_end(d);
}

#endif /* TESTS_SCREEN_RENDER_CHECK_H_ */
