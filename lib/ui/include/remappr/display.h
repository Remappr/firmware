/*
 * Remappr display data — DISPLAY_DATA codec (architecture plan §7, M10c). A
 * node's small OLED is updated by a flooded DISPLAY_DATA downstream verb: the
 * main floods {slot, flags, text} and every addressed node writes that text to
 * the addressed slot (a logical line/widget) of its character framebuffer.
 *
 * Sync-by-state, not by pixels (§7): only the per-slot text is on the wire, the
 * node renders glyphs locally via CFB (no LVGL). Pure C, no Zephyr dependency,
 * fully bounds-checked — the fuzzable codec the OLED driver subsystem builds on.
 *
 * Serialization rule (§12 applies bus-wide): little-endian, field-by-field;
 * structs are never cast to the wire.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_DISPLAY_H_
#define REMAPPR_DISPLAY_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Largest text payload one DISPLAY_DATA verb carries (one slot's string). */
#define REMAPPR_DISPLAY_TEXT_MAX 30U

/** Number of addressable display slots (logical lines/widgets). */
#define REMAPPR_DISPLAY_SLOTS 4U

/** DISPLAY_DATA render flags (byte 1). Append only — frozen wire constants. */
enum remappr_display_flag {
	REMAPPR_DISPLAY_FLAG_CLEAR  = 1u << 0, /* clear the whole screen first */
	REMAPPR_DISPLAY_FLAG_INVERT = 1u << 1, /* render this slot inverted */
};

/** Decoded DISPLAY_DATA (§7 payload). Host representation — not the wire. */
struct remappr_display_data {
	uint8_t slot;  /* logical slot/line, 0..REMAPPR_DISPLAY_SLOTS-1 */
	uint8_t flags; /* OR of enum remappr_display_flag */
	uint8_t len;   /* text length, <= REMAPPR_DISPLAY_TEXT_MAX */
	char    text[REMAPPR_DISPLAY_TEXT_MAX]; /* not NUL-terminated */
};

/** Fixed DISPLAY_DATA header before the variable text: slot + flags + len. */
#define REMAPPR_DISPLAY_WIRE_MIN 3U

/* ---- DISPLAY_DATA codec --------------------------------------------------- */

/**
 * Encode @p d into @p out (slot, flags, len, then len text bytes). @return the
 * wire length (REMAPPR_DISPLAY_WIRE_MIN + d->len), -EINVAL on a NULL arg or a
 * slot/len past its cap, or -ENOSPC if @p cap is too small.
 */
int remappr_display_encode(const struct remappr_display_data *d, uint8_t *out,
			   size_t cap);

/**
 * Decode a DISPLAY_DATA body (@p in, @p len) into @p d. Rejects a truncated
 * header, a length that overruns @p len, an out-of-range slot, or text past
 * REMAPPR_DISPLAY_TEXT_MAX. @return 0, -EINVAL, or -ENOSPC.
 */
int remappr_display_decode(const uint8_t *in, size_t len,
			   struct remappr_display_data *d);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DISPLAY_H_ */
