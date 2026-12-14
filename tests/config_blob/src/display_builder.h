/*
 * Test helper: a TBL_DISPLAY table (include/remappr/screen.h layout) inside a
 * blob built with blob_builder.h. Shared by tests/config_blob and tests/screen.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_TEST_DISPLAY_BUILDER_H_
#define REMAPPR_TEST_DISPLAY_BUILDER_H_

#include <remappr/config_blob.h>
#include <remappr/screen.h>

#include "blob_builder.h"

struct tw {
	uint8_t kind, flags, x, y, w, h, font, source;
	uint16_t arg, arg2;
};

struct tdisplay {
	uint16_t ver;
	const uint8_t (*pages)[4];
	uint8_t page_count;
	const struct tw *widgets;
	uint8_t widget_count;
	const char *strings;
	uint16_t strings_len;
	const uint8_t *bitmaps;
	uint16_t bitmaps_len;
};

static inline void bb_display(struct bb *b, const struct tdisplay *d)
{
	bb_table_begin(b, REMAPPR_TBL_DISPLAY, d->ver);
	bb_put8(b, d->page_count);
	bb_put8(b, d->widget_count);
	bb_put16(b, d->strings_len);
	bb_put16(b, d->bitmaps_len);
	bb_put16(b, 0);
	for (uint8_t i = 0; i < d->page_count; i++) {
		for (int k = 0; k < 4; k++) {
			bb_put8(b, d->pages[i][k]);
		}
	}
	for (uint8_t i = 0; i < d->widget_count; i++) {
		const struct tw *w = &d->widgets[i];

		bb_put8(b, w->kind);
		bb_put8(b, w->flags);
		bb_put8(b, w->x);
		bb_put8(b, w->y);
		bb_put8(b, w->w);
		bb_put8(b, w->h);
		bb_put8(b, w->font);
		bb_put8(b, w->source);
		bb_put16(b, w->arg);
		bb_put16(b, w->arg2);
	}
	for (uint16_t i = 0; i < d->strings_len; i++) {
		bb_put8(b, (uint8_t)d->strings[i]);
	}
	for (uint16_t i = 0; i < d->bitmaps_len; i++) {
		bb_put8(b, d->bitmaps[i]);
	}
	bb_table_end(b);
}

#endif /* REMAPPR_TEST_DISPLAY_BUILDER_H_ */
