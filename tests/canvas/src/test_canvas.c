/*
 * Canvas: drawing, the font, rotation + inversion and the packing to each
 * panel layout (display part design §2).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <remappr/canvas.h>

static uint8_t buf[REMAPPR_CANVAS_BYTES(16, 16)];
static struct remappr_canvas cv;

static void before(void *f)
{
	ARG_UNUSED(f);
	remappr_canvas_init(&cv, buf, 16, 16);
}

ZTEST(canvas, test_pixels_and_clipping)
{
	remappr_canvas_set(&cv, 0, 0, true);
	remappr_canvas_set(&cv, 15, 15, true);
	remappr_canvas_set(&cv, 16, 0, true); /* outside: ignored */
	remappr_canvas_set(&cv, -1, 3, true);
	zassert_true(remappr_canvas_get(&cv, 0, 0));
	zassert_true(remappr_canvas_get(&cv, 15, 15));
	zassert_false(remappr_canvas_get(&cv, 16, 0));
	zassert_equal(buf[0], 0x80, "bit 7 = leftmost");

	remappr_canvas_fill(&cv, 14, 14, 10, 10, true); /* clipped to 2x2 */
	zassert_true(remappr_canvas_get(&cv, 14, 14));
	remappr_canvas_invert(&cv, 0, 0, 2, 1);
	zassert_false(remappr_canvas_get(&cv, 0, 0));
	zassert_true(remappr_canvas_get(&cv, 1, 0));
	remappr_canvas_clear(&cv);
	remappr_canvas_frame(&cv, 2, 2, 4, 3);
	zassert_true(remappr_canvas_get(&cv, 2, 2) && remappr_canvas_get(&cv, 5, 4));
	zassert_false(remappr_canvas_get(&cv, 3, 3), "outline only");
}

ZTEST(canvas, test_text)
{
	/* 'I' = .###. / ..#.. x5 / .###. */
	zassert_equal(remappr_canvas_text(&cv, 0, 0, "I", 1, 1), 6);
	zassert_false(remappr_canvas_get(&cv, 0, 0));
	zassert_true(remappr_canvas_get(&cv, 1, 0) && remappr_canvas_get(&cv, 3, 0));
	zassert_true(remappr_canvas_get(&cv, 2, 3));
	zassert_false(remappr_canvas_get(&cv, 1, 3));
	zassert_false(remappr_canvas_get(&cv, 5, 0), "spacing column");
	zassert_equal(remappr_canvas_text_width(3, 2), 36);

	remappr_canvas_clear(&cv);
	remappr_canvas_text(&cv, 0, 0, "\x01", 1, 1); /* not printable: '?' */
	zassert_true(remappr_canvas_get(&cv, 1, 0), "'?' top row .###.");
	remappr_canvas_clear(&cv);
	remappr_canvas_text(&cv, 0, 0, "|", 1, 2); /* scale 2: column 2 -> px 4,5 */
	zassert_true(remappr_canvas_get(&cv, 4, 0) && remappr_canvas_get(&cv, 5, 13));
	zassert_false(remappr_canvas_get(&cv, 3, 0));
}

ZTEST(canvas, test_bitmap)
{
	const uint8_t img[] = {0xA0, 0x40}; /* 3x2: #.# / .#. */

	remappr_canvas_bitmap(&cv, 1, 1, 3, 2, img);
	zassert_true(remappr_canvas_get(&cv, 1, 1) && remappr_canvas_get(&cv, 3, 1));
	zassert_false(remappr_canvas_get(&cv, 2, 1));
	zassert_true(remappr_canvas_get(&cv, 2, 2));
}

static const struct remappr_canvas_format vtiled = {
	.layout = REMAPPR_CANVAS_MONO_VTILED, .lit_is_one = true,
};

ZTEST(canvas, test_pack_vtiled_like_ssd1306)
{
	uint8_t out[16];

	remappr_canvas_set(&cv, 0, 0, true);
	remappr_canvas_set(&cv, 3, 7, true);
	zassert_equal(remappr_canvas_pack(&cv, 16, 16, 0, false, &vtiled, 0, 8, out, sizeof(out)),
		      16);
	zassert_equal(out[0], 0x01, "bit 0 = top row");
	zassert_equal(out[3], 0x80);
	zassert_equal(out[1], 0x00);

	/* MONO10 panel: lit = 0 bit; invert flips back. */
	const struct remappr_canvas_format mono10 = {.layout = REMAPPR_CANVAS_MONO_VTILED};

	remappr_canvas_pack(&cv, 16, 16, 0, false, &mono10, 0, 8, out, sizeof(out));
	zassert_equal(out[0], 0xFE);
	remappr_canvas_pack(&cv, 16, 16, 0, true, &mono10, 0, 8, out, sizeof(out));
	zassert_equal(out[0], 0x01);

	/* Bad bands are refused. */
	zassert_equal(remappr_canvas_pack(&cv, 16, 16, 0, false, &vtiled, 4, 8, out, sizeof(out)),
		      0, "not a page boundary");
	zassert_equal(remappr_canvas_pack(&cv, 16, 16, 0, false, &vtiled, 0, 16, out, 16), 0,
		      "too small");
}

ZTEST(canvas, test_rotation)
{
	uint8_t out[REMAPPR_CANVAS_BYTES(16, 8)];
	uint16_t w, h;
	static uint8_t rb[REMAPPR_CANVAS_BYTES(8, 16)];
	struct remappr_canvas r;
	const struct remappr_canvas_format ht = {
		.layout = REMAPPR_CANVAS_MONO_HTILED, .msb_first = true, .lit_is_one = true,
	};

	/* A 16x8 panel turned 90 degrees shows an 8x16 canvas. */
	remappr_canvas_logical_size(16, 8, REMAPPR_CANVAS_ROT_90, &w, &h);
	zassert_equal(w, 8);
	zassert_equal(h, 16);
	remappr_canvas_init(&r, rb, w, h);
	remappr_canvas_set(&r, 0, 0, true); /* logical top-left */

	/* Clockwise 90: the logical top-left lands at the physical top-right. */
	remappr_canvas_pack(&r, 16, 8, REMAPPR_CANVAS_ROT_90, false, &ht, 0, 8, out, sizeof(out));
	zassert_equal(out[1], 0x01, "physical (15, 0)");
	zassert_equal(out[0], 0x00);

	/* 180 on the square canvas: top-left -> bottom-right. */
	remappr_canvas_set(&cv, 0, 0, true);
	uint8_t sq[REMAPPR_CANVAS_BYTES(16, 16)];

	remappr_canvas_pack(&cv, 16, 16, REMAPPR_CANVAS_ROT_180, false, &ht, 0, 16, sq,
			    sizeof(sq));
	zassert_equal(sq[31], 0x01, "physical (15, 15)");
	zassert_equal(sq[0], 0x00);

	/* 270: top-left -> bottom-left. */
	remappr_canvas_pack(&cv, 16, 16, REMAPPR_CANVAS_ROT_270, false, &ht, 0, 16, sq,
			    sizeof(sq));
	zassert_equal(sq[30], 0x80, "physical (0, 15)");
}

ZTEST(canvas, test_pack_bytes_per_pixel)
{
	const struct remappr_canvas_format rgb565 = {
		.layout = REMAPPR_CANVAS_BYTES_PER_PIXEL, .bpp = 2,
		.fg = {0xFF, 0xFF}, .bg = {0x00, 0x00},
	};
	uint8_t out[16 * 2];

	remappr_canvas_set(&cv, 1, 0, true);
	zassert_equal(remappr_canvas_pack(&cv, 16, 16, 0, false, &rgb565, 0, 1, out, sizeof(out)),
		      32);
	zassert_equal(out[0], 0x00);
	zassert_equal(out[2], 0xFF);
	zassert_equal(out[3], 0xFF);
	zassert_equal(remappr_canvas_band_bytes(&rgb565, 16, 3), 96);
}

/* What rotation 0 must pack, pixel by pixel from the canvas: the slow way
 * the byte-wise path replaces. */
static uint8_t want_bit(const struct remappr_canvas *c, const struct remappr_canvas_format *f,
			bool invert, int x, int y, unsigned int pos)
{
	const bool on = (remappr_canvas_get(c, x, y) != invert) == f->lit_is_one;

	return on ? (uint8_t)(1U << (f->msb_first ? 7U - pos : pos)) : 0U;
}

static void want_pack(const struct remappr_canvas *c, const struct remappr_canvas_format *f,
		      bool invert, uint16_t y0, uint16_t rows, uint8_t *out)
{
	const size_t rs = ((size_t)c->w + 7U) / 8U;

	memset(out, 0, remappr_canvas_band_bytes(f, c->w, rows));
	for (uint16_t r = 0; r < rows; r++) {
		for (uint16_t x = 0; x < c->w; x++) {
			if (f->layout == REMAPPR_CANVAS_MONO_VTILED) {
				out[(r / 8U) * c->w + x] |= want_bit(c, f, invert, x, y0 + r, r % 8U);
			} else {
				out[r * rs + x / 8U] |= want_bit(c, f, invert, x, y0 + r, x % 8U);
			}
		}
	}
}

ZTEST(canvas, test_rotation_0_packs_as_the_pixel_map_does)
{
	static uint8_t ob[REMAPPR_CANVAS_BYTES(21, 16)];
	struct remappr_canvas odd;
	uint8_t got[21 * 2];
	uint8_t want[21 * 2];
	uint32_t seed = 0x1234567U;

	/* 21 wide: the last byte of a row is part padding. */
	remappr_canvas_init(&odd, ob, 21, 16);
	for (int y = 0; y < 16; y++) {
		for (int x = 0; x < 21; x++) {
			seed = seed * 1103515245U + 12345U;
			remappr_canvas_set(&odd, x, y, (seed >> 16) & 1U);
		}
	}
	for (unsigned int k = 0; k < 16U; k++) {
		const struct remappr_canvas_format f = {
			.layout = (k & 1U) ? REMAPPR_CANVAS_MONO_HTILED : REMAPPR_CANVAS_MONO_VTILED,
			.msb_first = (k & 2U) != 0U,
			.lit_is_one = (k & 4U) != 0U,
		};
		const bool invert = (k & 8U) != 0U;
		const size_t n = remappr_canvas_band_bytes(&f, 21, 8);

		zassert_equal(remappr_canvas_pack(&odd, 21, 16, REMAPPR_CANVAS_ROT_0, invert, &f, 8,
						  8, got, sizeof(got)),
			      n);
		want_pack(&odd, &f, invert, 8, 8, want);
		zassert_mem_equal(got, want, n, "format %u", k);
	}
}

ZTEST_SUITE(canvas, NULL, NULL, before, NULL, NULL);
