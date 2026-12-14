// Pattern check: no GoF pattern (-) — rejected — pure drawing + packing functions over one struct; rotation is a coefficient table (Dispatch Map, Tier 0), the per-layout pack a three-entry function table; rotation 0 takes a guard-clause fast path in each mono packer.
/*
 * Remappr canvas: 1-bit drawing + packing to any panel format.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <remappr/canvas.h>

static size_t stride(const struct remappr_canvas *c)
{
	return ((size_t)c->w + 7U) / 8U;
}

static bool inside(const struct remappr_canvas *c, int x, int y)
{
	return x >= 0 && y >= 0 && x < (int)c->w && y < (int)c->h;
}

void remappr_canvas_init(struct remappr_canvas *c, uint8_t *buf, uint16_t w, uint16_t h)
{
	c->buf = buf;
	c->w = w;
	c->h = h;
	remappr_canvas_clear(c);
}

void remappr_canvas_clear(struct remappr_canvas *c)
{
	memset(c->buf, 0, REMAPPR_CANVAS_BYTES(c->w, c->h));
}

void remappr_canvas_set(struct remappr_canvas *c, int x, int y, bool on)
{
	if (!inside(c, x, y)) {
		return;
	}
	uint8_t *b = &c->buf[(size_t)y * stride(c) + (size_t)x / 8U];
	const uint8_t bit = (uint8_t)(0x80U >> ((unsigned int)x % 8U));

	*b = on ? (uint8_t)(*b | bit) : (uint8_t)(*b & ~bit);
}

bool remappr_canvas_get(const struct remappr_canvas *c, int x, int y)
{
	if (!inside(c, x, y)) {
		return false;
	}
	return (c->buf[(size_t)y * stride(c) + (size_t)x / 8U] & (0x80U >> ((unsigned int)x % 8U))) !=
	       0U;
}

/* [x0, x1) x [y0, y1) clipped to the canvas; false when nothing is left. */
static bool clip(const struct remappr_canvas *c, int x, int y, int w, int h, int *x0, int *y0,
		 int *x1, int *y1)
{
	*x0 = (x < 0) ? 0 : x;
	*y0 = (y < 0) ? 0 : y;
	*x1 = (x + w > (int)c->w) ? (int)c->w : x + w;
	*y1 = (y + h > (int)c->h) ? (int)c->h : y + h;
	return *x0 < *x1 && *y0 < *y1;
}

void remappr_canvas_fill(struct remappr_canvas *c, int x, int y, int w, int h, bool on)
{
	int x0, y0, x1, y1;

	if (!clip(c, x, y, w, h, &x0, &y0, &x1, &y1)) {
		return;
	}
	for (int yy = y0; yy < y1; yy++) {
		for (int xx = x0; xx < x1; xx++) {
			remappr_canvas_set(c, xx, yy, on);
		}
	}
}

void remappr_canvas_invert(struct remappr_canvas *c, int x, int y, int w, int h)
{
	int x0, y0, x1, y1;

	if (!clip(c, x, y, w, h, &x0, &y0, &x1, &y1)) {
		return;
	}
	for (int yy = y0; yy < y1; yy++) {
		for (int xx = x0; xx < x1; xx++) {
			remappr_canvas_set(c, xx, yy, !remappr_canvas_get(c, xx, yy));
		}
	}
}

void remappr_canvas_frame(struct remappr_canvas *c, int x, int y, int w, int h)
{
	if (w <= 0 || h <= 0) {
		return;
	}
	remappr_canvas_fill(c, x, y, w, 1, true);
	remappr_canvas_fill(c, x, y + h - 1, w, 1, true);
	remappr_canvas_fill(c, x, y, 1, h, true);
	remappr_canvas_fill(c, x + w - 1, y, 1, h, true);
}

uint16_t remappr_canvas_text_width(size_t len, uint8_t scale)
{
	return (uint16_t)(len * REMAPPR_FONT_CELL_W * (scale == 0U ? 1U : scale));
}

static const uint8_t *glyph(char ch)
{
	const unsigned int u = (unsigned char)ch;

	if (u < REMAPPR_FONT_FIRST || u >= REMAPPR_FONT_FIRST + REMAPPR_FONT_GLYPHS) {
		return remappr_font_5x7['?' - REMAPPR_FONT_FIRST];
	}
	return remappr_font_5x7[u - REMAPPR_FONT_FIRST];
}

uint16_t remappr_canvas_text(struct remappr_canvas *c, int x, int y, const char *s, size_t len,
			     uint8_t scale)
{
	const int k = (scale == 0U) ? 1 : scale;

	for (size_t i = 0; i < len; i++) {
		const uint8_t *g = glyph(s[i]);
		const int cx = x + (int)i * REMAPPR_FONT_CELL_W * k;

		for (int r = 0; r < REMAPPR_FONT_ROWS; r++) {
			for (int col = 0; col < 5; col++) {
				if ((g[r] >> (4 - col)) & 1U) {
					remappr_canvas_fill(c, cx + col * k, y + r * k, k, k, true);
				}
			}
		}
	}
	return remappr_canvas_text_width(len, (uint8_t)k);
}

void remappr_canvas_bitmap(struct remappr_canvas *c, int x, int y, uint16_t w, uint16_t h,
			   const uint8_t *rows)
{
	const size_t rs = ((size_t)w + 7U) / 8U;

	for (uint16_t r = 0; r < h; r++) {
		for (uint16_t col = 0; col < w; col++) {
			if (rows[(size_t)r * rs + col / 8U] & (0x80U >> (col % 8U))) {
				remappr_canvas_set(c, x + col, y + r, true);
			}
		}
	}
}

/* ---- to the panel ---------------------------------------------------------- */

/* Physical (px, py) -> logical: lx = ax*px + bx*py + offset, same for ly; a
 * negative coefficient adds (that dimension - 1). Rotation is clockwise. */
static const struct {
	int8_t ax, bx, ay, by;
} rot_map[] = {
	[REMAPPR_CANVAS_ROT_0] = {1, 0, 0, 1},
	[REMAPPR_CANVAS_ROT_90] = {0, 1, -1, 0},
	[REMAPPR_CANVAS_ROT_180] = {-1, 0, 0, -1},
	[REMAPPR_CANVAS_ROT_270] = {0, -1, 1, 0},
};

void remappr_canvas_logical_size(uint16_t pw, uint16_t ph, uint8_t rot, uint16_t *w,
				 uint16_t *h)
{
	const bool swap = (rot & 1U) != 0U;

	*w = swap ? ph : pw;
	*h = swap ? pw : ph;
}

static int coord(int a, int b, int px, int py, uint16_t pw, uint16_t ph)
{
	return a * px + b * py + (a < 0 ? pw - 1 : 0) + (b < 0 ? ph - 1 : 0);
}

/* Is physical pixel (px, py) lit, after rotation and inversion? */
static bool lit(const struct remappr_canvas *c, uint16_t pw, uint16_t ph, uint8_t rot,
		bool invert, int px, int py)
{
	const uint8_t r = (rot < sizeof(rot_map) / sizeof(rot_map[0])) ? rot : 0U;
	const int lx = coord(rot_map[r].ax, rot_map[r].bx, px, py, pw, ph);
	const int ly = coord(rot_map[r].ay, rot_map[r].by, px, py, pw, ph);

	return remappr_canvas_get(c, lx, ly) != invert;
}

uint8_t remappr_canvas_row_unit(const struct remappr_canvas_format *f)
{
	return (f->layout == REMAPPR_CANVAS_MONO_VTILED) ? 8U : 1U;
}

size_t remappr_canvas_band_bytes(const struct remappr_canvas_format *f, uint16_t pw,
				 uint16_t rows)
{
	if (f->layout == REMAPPR_CANVAS_MONO_VTILED) {
		return (size_t)pw * ((rows + 7U) / 8U);
	}
	if (f->layout == REMAPPR_CANVAS_MONO_HTILED) {
		return (((size_t)pw + 7U) / 8U) * rows;
	}
	return (size_t)pw * rows * f->bpp;
}

/* One band's view of the job, shared by the packers. */
struct band {
	const struct remappr_canvas *c;
	const struct remappr_canvas_format *f;
	uint16_t pw, ph;
	uint8_t rot;
	bool invert;
	uint16_t y0, rows;
	uint8_t *out;
};

static uint8_t mono_bit(const struct band *b, int px, int py, unsigned int pos)
{
	const bool on = lit(b->c, b->pw, b->ph, b->rot, b->invert, px, py) == b->f->lit_is_one;
	const unsigned int shift = b->f->msb_first ? 7U - pos : pos;

	return on ? (uint8_t)(1U << shift) : 0U;
}

/* Rotation 0 on a canvas of the panel's own size: a panel row is a canvas
 * row, so the packers read the buffer a byte at a time instead of mapping
 * every pixel through the rotation. */
static bool straight(const struct band *b)
{
	return b->rot == REMAPPR_CANVAS_ROT_0 && b->c->w == b->pw && b->c->h == b->ph;
}

/* XOR from a canvas byte (1 = lit) to the panel's bits, after invert. */
static uint8_t flip_of(const struct band *b)
{
	return (b->invert == b->f->lit_is_one) ? 0xFFU : 0x00U;
}

static uint8_t rev8(uint8_t v)
{
	v = (uint8_t)(((v & 0xF0U) >> 4) | ((v & 0x0FU) << 4));
	v = (uint8_t)(((v & 0xCCU) >> 2) | ((v & 0x33U) << 2));
	return (uint8_t)(((v & 0xAAU) >> 1) | ((v & 0x55U) << 1));
}

/* Bit @p m into @p o[x] for every lit pixel x of canvas row @p row. */
static void or_row(uint8_t *o, const uint8_t *row, uint16_t pw, uint8_t m)
{
	for (uint16_t x = 0; x < pw; x++) {
		if (row[x / 8U] & (0x80U >> (x % 8U))) {
			o[x] |= m;
		}
	}
}

static void pack_vtiled_straight(const struct band *b)
{
	const size_t rs = stride(b->c);
	const uint8_t flip = flip_of(b);

	for (uint16_t page = 0; page < b->rows / 8U; page++) {
		uint8_t *o = &b->out[(size_t)page * b->pw];
		const uint8_t *top = &b->c->buf[((size_t)b->y0 + page * 8U) * rs];

		memset(o, 0, b->pw);
		for (unsigned int bit = 0; bit < 8U; bit++) {
			const uint8_t m = (uint8_t)(b->f->msb_first ? 0x80U >> bit : 1U << bit);

			or_row(o, top + bit * rs, b->pw, m);
		}
		for (uint16_t x = 0; flip != 0U && x < b->pw; x++) {
			o[x] ^= flip;
		}
	}
}

static void pack_vtiled(const struct band *b)
{
	if (straight(b)) {
		pack_vtiled_straight(b);
		return;
	}
	for (uint16_t page = 0; page < b->rows / 8U; page++) {
		for (uint16_t x = 0; x < b->pw; x++) {
			uint8_t v = 0U;

			for (unsigned int bit = 0; bit < 8U; bit++) {
				v |= mono_bit(b, x, b->y0 + page * 8 + (int)bit, bit);
			}
			b->out[(size_t)page * b->pw + x] = v;
		}
	}
}

/* A panel row is the canvas row's bytes, flipped, bit-reversed when the
 * panel's first pixel is bit 0; the bits past the last pixel stay 0. */
static void pack_htiled_straight(const struct band *b)
{
	const size_t rs = stride(b->c);
	const uint8_t flip = flip_of(b);
	const unsigned int tail = b->pw % 8U;
	const uint8_t last = (tail == 0U) ? 0xFFU : (uint8_t)(0xFFU << (8U - tail));

	for (uint16_t r = 0; r < b->rows; r++) {
		const uint8_t *src = &b->c->buf[((size_t)b->y0 + r) * rs];
		uint8_t *dst = &b->out[(size_t)r * rs];

		for (size_t i = 0; i < rs; i++) {
			const uint8_t v = (uint8_t)((src[i] ^ flip) & ((i + 1U == rs) ? last : 0xFFU));

			dst[i] = b->f->msb_first ? v : rev8(v);
		}
	}
}

static void pack_htiled(const struct band *b)
{
	const size_t rs = ((size_t)b->pw + 7U) / 8U;

	if (straight(b)) {
		pack_htiled_straight(b);
		return;
	}
	memset(b->out, 0, rs * b->rows);
	for (uint16_t r = 0; r < b->rows; r++) {
		for (uint16_t x = 0; x < b->pw; x++) {
			b->out[r * rs + x / 8U] |= mono_bit(b, x, b->y0 + r, x % 8U);
		}
	}
}

static void pack_bytes(const struct band *b)
{
	uint8_t *o = b->out;

	for (uint16_t r = 0; r < b->rows; r++) {
		for (uint16_t x = 0; x < b->pw; x++) {
			const bool on = lit(b->c, b->pw, b->ph, b->rot, b->invert, x, b->y0 + r);

			memcpy(o, on ? b->f->fg : b->f->bg, b->f->bpp);
			o += b->f->bpp;
		}
	}
}

static void (*const packers[])(const struct band *b) = {
	[REMAPPR_CANVAS_MONO_VTILED] = pack_vtiled,
	[REMAPPR_CANVAS_MONO_HTILED] = pack_htiled,
	[REMAPPR_CANVAS_BYTES_PER_PIXEL] = pack_bytes,
};

size_t remappr_canvas_pack(const struct remappr_canvas *c, uint16_t pw, uint16_t ph, uint8_t rot,
			   bool invert, const struct remappr_canvas_format *f, uint16_t y0,
			   uint16_t rows, uint8_t *out, size_t cap)
{
	const uint8_t unit = remappr_canvas_row_unit(f);
	const size_t need = remappr_canvas_band_bytes(f, pw, rows);

	if (f->layout >= sizeof(packers) / sizeof(packers[0]) || rows == 0U ||
	    (y0 % unit) != 0U || (rows % unit) != 0U || (uint32_t)y0 + rows > ph || need > cap) {
		return 0U;
	}
	if (f->layout == REMAPPR_CANVAS_BYTES_PER_PIXEL && (f->bpp == 0U || f->bpp > 4U)) {
		return 0U;
	}
	const struct band b = {
		.c = c, .f = f, .pw = pw, .ph = ph, .rot = rot, .invert = invert,
		.y0 = y0, .rows = rows, .out = out,
	};

	packers[f->layout](&b);
	return need;
}
