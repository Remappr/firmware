// Pattern check: no GoF pattern (-) — rejected — plain C drawing + pixel-format packing over one struct; the per-format pack is a small dispatch, no polymorphism.
/*
 * Remappr canvas (display part design §2): a 1-bit drawing surface for any
 * panel, with its own 5x7 font. Pure C, no Zephyr dependency, unit-tested.
 *
 * A canvas is the panel as the content sees it (its logical size, after the
 * panel's rotation). Drawing sets "lit" pixels; remappr_canvas_pack() then
 * turns rows of the physical panel into the bytes its driver takes (mono
 * vertical or horizontal tiling, bit order, colour bytes per pixel), applying
 * the rotation and inversion there, so every driver gets them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CANVAS_H_
#define REMAPPR_CANVAS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The font: printable ASCII, 5x7 pixels in a 6x8 cell (one column and one
 *  row of space). Row byte bit 4 = the leftmost pixel. */
#define REMAPPR_FONT_FIRST  0x20
#define REMAPPR_FONT_GLYPHS 95
#define REMAPPR_FONT_ROWS   7
#define REMAPPR_FONT_CELL_W 6
#define REMAPPR_FONT_CELL_H 8

extern const uint8_t remappr_font_5x7[REMAPPR_FONT_GLYPHS][REMAPPR_FONT_ROWS];

/** Rotation of the content on the panel, clockwise (the ROTATION setting). */
enum remappr_canvas_rotation {
	REMAPPR_CANVAS_ROT_0   = 0,
	REMAPPR_CANVAS_ROT_90  = 1,
	REMAPPR_CANVAS_ROT_180 = 2,
	REMAPPR_CANVAS_ROT_270 = 3,
};

/** Bytes a canvas of @p w x @p h pixels needs (rows of whole bytes). */
#define REMAPPR_CANVAS_BYTES(w, h) ((((size_t)(w) + 7U) / 8U) * (size_t)(h))

/** A drawing surface: @p w x @p h logical pixels, 1 bit each, row-major,
 *  each row (@p w + 7) / 8 bytes, bit 7 = the leftmost pixel. */
struct remappr_canvas {
	uint8_t *buf;
	uint16_t w;
	uint16_t h;
};

/** Set up @p c over @p buf (REMAPPR_CANVAS_BYTES(w, h) bytes) and clear it. */
void remappr_canvas_init(struct remappr_canvas *c, uint8_t *buf, uint16_t w, uint16_t h);

/** Every pixel off. */
void remappr_canvas_clear(struct remappr_canvas *c);

/** Pixel (@p x, @p y) on or off; outside the canvas is ignored. */
void remappr_canvas_set(struct remappr_canvas *c, int x, int y, bool on);

/** Is pixel (@p x, @p y) on? Outside the canvas reads off. */
bool remappr_canvas_get(const struct remappr_canvas *c, int x, int y);

/** Fill (or clear) a rectangle, clipped to the canvas. */
void remappr_canvas_fill(struct remappr_canvas *c, int x, int y, int w, int h, bool on);

/** Flip every pixel of a rectangle, clipped to the canvas. */
void remappr_canvas_invert(struct remappr_canvas *c, int x, int y, int w, int h);

/** A one-pixel outline of a rectangle, clipped to the canvas. */
void remappr_canvas_frame(struct remappr_canvas *c, int x, int y, int w, int h);

/** Width in pixels @p len characters take at @p scale (cell 6 x scale). */
uint16_t remappr_canvas_text_width(size_t len, uint8_t scale);

/**
 * Draw @p len characters of @p s with the top-left of the first cell at
 * (@p x, @p y), each pixel @p scale x @p scale (1 = 6x8 cells, 2 = 12x16).
 * A character outside printable ASCII draws as '?'. Clipped to the canvas.
 * @return the width drawn (remappr_canvas_text_width).
 */
uint16_t remappr_canvas_text(struct remappr_canvas *c, int x, int y, const char *s, size_t len,
			     uint8_t scale);

/**
 * Draw a 1-bit bitmap of @p w x @p h pixels (rows of whole bytes, bit 7 =
 * leftmost) at (@p x, @p y): set pixels light, clear ones are left as they are.
 */
void remappr_canvas_bitmap(struct remappr_canvas *c, int x, int y, uint16_t w, uint16_t h,
			   const uint8_t *rows);

/* ---- to the panel ---------------------------------------------------------- */

/** The logical size a panel of @p pw x @p ph shows at rotation @p rot. */
void remappr_canvas_logical_size(uint16_t pw, uint16_t ph, uint8_t rot, uint16_t *w,
				 uint16_t *h);

/** How the panel takes pixels. */
enum remappr_canvas_layout {
	/** Mono, a byte = 8 rows of one column (pages of 8 rows), as SSD1306 /
	 *  SH1106. Bit 0 = the top row unless msb_first. */
	REMAPPR_CANVAS_MONO_VTILED = 0,
	/** Mono, a byte = 8 columns of one row. Bit 0 = the leftmost unless
	 *  msb_first. */
	REMAPPR_CANVAS_MONO_HTILED = 1,
	/** Colour or grey, @ref remappr_canvas_format.bpp bytes per pixel,
	 *  row-major: each pixel is the fg or bg byte pattern. */
	REMAPPR_CANVAS_BYTES_PER_PIXEL = 2,
};

/** One panel's pixel format. */
struct remappr_canvas_format {
	uint8_t layout;  /* enum remappr_canvas_layout */
	bool msb_first;  /* mono: bit 7 is the first row / column  */
	bool lit_is_one; /* mono: a lit pixel is a 1 bit           */
	uint8_t bpp;     /* bytes per pixel (BYTES_PER_PIXEL), 1..4 */
	uint8_t fg[4];   /* a lit pixel's bytes                    */
	uint8_t bg[4];   /* a dark pixel's bytes                   */
};

/** Rows that must go together for @p f (8 for vertical tiling, else 1). */
uint8_t remappr_canvas_row_unit(const struct remappr_canvas_format *f);

/** Bytes physical rows [@p y0, @p y0 + @p rows) of a @p pw wide panel take. */
size_t remappr_canvas_band_bytes(const struct remappr_canvas_format *f, uint16_t pw,
				 uint16_t rows);

/**
 * Pack physical rows [@p y0, @p y0 + @p rows) of a @p pw x @p ph panel from
 * @p c (whose size is the panel's logical size at @p rot) into @p out, in
 * @p f's format, every pixel flipped when @p invert. @p y0 and @p rows are
 * multiples of remappr_canvas_row_unit(f).
 * @return bytes written, or 0 when @p cap is too small or the band is bad.
 */
size_t remappr_canvas_pack(const struct remappr_canvas *c, uint16_t pw, uint16_t ph, uint8_t rot,
			   bool invert, const struct remappr_canvas_format *f, uint16_t y0,
			   uint16_t rows, uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CANVAS_H_ */
