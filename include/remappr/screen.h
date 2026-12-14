// Pattern check: no GoF pattern (-) — rejected — wire types + registry ids for TBL_DISPLAY; data only.
/*
 * Remappr screens: what each display shows (display part design §3).
 *
 * TBL_DISPLAY (config table 31, version 1) — little-endian:
 *
 *   u8  page_count
 *   u8  widget_count
 *   u16 strings_len          ; string pool bytes
 *   u16 bitmaps_len          ; bitmap pool bytes
 *   u16 reserved (0)
 *   page_count x 4 B:        u8 part, u8 first_widget, u8 widget_count, u8 flags
 *   widget_count x 12 B:     u8 kind, u8 flags, u8 x, u8 y, u8 w, u8 h, u8 font,
 *                            u8 source, u16 arg, u16 arg2
 *   string pool, bitmap pool (1-bit rows, bit 7 = leftmost, rows of whole bytes)
 *
 * A page belongs to one DISPLAY part (by part index); its widgets are drawn
 * in order on the part's canvas, in the panel's logical pixels (after its
 * rotation). Widget meaning by kind:
 *
 *   TEXT   arg = string offset, arg2 = string length
 *   VALUE  source = what it shows (REMAPPR_SCREEN_SRC_*), drawn as text
 *   BAR    source = the value, arg2 = the value that fills the bar
 *   IMAGE  arg = bitmap offset, arg2 = width | height << 8
 *   CLOCK  source = REMAPPR_SCREEN_CLOCK_* format, the time from the host
 *   RECT   filled, or an outline with REMAPPR_SCREEN_W_FRAME
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_SCREEN_H_
#define REMAPPR_SCREEN_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_SCREEN_TBL_HDR_LEN    8U
#define REMAPPR_SCREEN_TBL_PAGE_LEN   4U
#define REMAPPR_SCREEN_TBL_WIDGET_LEN 12U

/* What one device holds (the decoder refuses more). */
#ifndef REMAPPR_SCREEN_PAGES_MAX
#define REMAPPR_SCREEN_PAGES_MAX 16U
#endif
#ifndef REMAPPR_SCREEN_WIDGETS_MAX
#define REMAPPR_SCREEN_WIDGETS_MAX 64U
#endif
#ifndef REMAPPR_SCREEN_STRINGS_MAX
#define REMAPPR_SCREEN_STRINGS_MAX 1024U
#endif
#ifndef REMAPPR_SCREEN_BITMAPS_MAX
#define REMAPPR_SCREEN_BITMAPS_MAX 4096U
#endif

/** Widget kinds (append-only, wire). */
enum remappr_screen_kind {
	REMAPPR_SCREEN_TEXT  = 1,
	REMAPPR_SCREEN_VALUE = 2,
	REMAPPR_SCREEN_BAR   = 3,
	REMAPPR_SCREEN_IMAGE = 4,
	REMAPPR_SCREEN_CLOCK = 5,
	REMAPPR_SCREEN_RECT  = 6,
};

/** Widget flags. */
#define REMAPPR_SCREEN_W_INVERT      (1U << 0) /* the widget's box inverted after drawing */
#define REMAPPR_SCREEN_W_ALIGN_SHIFT 1U        /* bits 1-2: 0 left, 1 centre, 2 right   */
#define REMAPPR_SCREEN_W_ALIGN_MASK  (3U << REMAPPR_SCREEN_W_ALIGN_SHIFT)
#define REMAPPR_SCREEN_W_FRAME       (1U << 3) /* a one-pixel outline around the box     */

#define REMAPPR_SCREEN_ALIGN_LEFT   0U
#define REMAPPR_SCREEN_ALIGN_CENTRE 1U
#define REMAPPR_SCREEN_ALIGN_RIGHT  2U

/** Fonts: the 5x7 font at scale 1 (6x8 cells) or 2 (12x16). */
#define REMAPPR_SCREEN_FONT_SMALL 0U
#define REMAPPR_SCREEN_FONT_LARGE 1U

/** Page flags. */
#define REMAPPR_SCREEN_PAGE_DEFAULT (1U << 0) /* shown first on its display */

/** CLOCK formats (widget source). */
#define REMAPPR_SCREEN_CLOCK_HM   0U /* 14:05      */
#define REMAPPR_SCREEN_CLOCK_HMS  1U /* 14:05:09   */
#define REMAPPR_SCREEN_CLOCK_DATE 2U /* 2026-11-12 */

/** Value sources (registry, append-only, wire). A source no service on the
 *  device provides shows "--". */
#define REMAPPR_SCREEN_SRC_ACTIVE_LAYER 0x01 /* number of the top active layer  */
#define REMAPPR_SCREEN_SRC_BATTERY      0x02 /* charge %                        */
#define REMAPPR_SCREEN_SRC_CHARGING     0x03 /* 0 / 1                           */
#define REMAPPR_SCREEN_SRC_CONNECTION   0x04 /* text: USB, 2.4G, BT n           */
#define REMAPPR_SCREEN_SRC_CAPS_LOCK    0x05 /* 0 / 1, host keyboard LED        */
#define REMAPPR_SCREEN_SRC_NUM_LOCK     0x06 /* 0 / 1, host keyboard LED        */
#define REMAPPR_SCREEN_SRC_WPM          0x07 /* words per minute                */
#define REMAPPR_SCREEN_SRC_DEVICE_NAME  0x08 /* text                            */
/** 0x40 + k: host value key k (HOST namespace, design §4). */
#define REMAPPR_SCREEN_SRC_HOST         0x40
#define REMAPPR_SCREEN_SRC_HOST_TIME    (REMAPPR_SCREEN_SRC_HOST + 0x01)

/** One page (decoded). */
struct remappr_screen_page {
	uint8_t part;
	uint8_t first;
	uint8_t count;
	uint8_t flags;
};

/** One widget (decoded). */
struct remappr_screen_widget {
	uint8_t kind;
	uint8_t flags;
	uint8_t x;
	uint8_t y;
	uint8_t w;
	uint8_t h;
	uint8_t font;
	uint8_t source;
	uint16_t arg;
	uint16_t arg2;
};

/** A TBL_DISPLAY in place, inside the blob (remappr_config_display_view). */
struct remappr_screen_view {
	uint8_t page_count;
	uint8_t widget_count;
	uint16_t strings_len;
	uint16_t bitmaps_len;
	const uint8_t *pages;
	const uint8_t *widgets;
	const uint8_t *strings;
	const uint8_t *bitmaps;
};

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SCREEN_H_ */
