/*
 * Remappr DISPLAY_DATA wire codec (architecture plan §7, M10c): the variable
 * body of the downstream DISPLAY_DATA control frame. See
 * lib/ui/include/remappr/display.h. Pure C, fully bounds-checked.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/display.h>

#include <errno.h>
#include <string.h>

int remappr_display_encode(const struct remappr_display_data *d, uint8_t *out,
			   size_t cap)
{
	if (d == NULL || out == NULL) {
		return -EINVAL;
	}
	if (d->slot >= REMAPPR_DISPLAY_SLOTS || d->len > REMAPPR_DISPLAY_TEXT_MAX) {
		return -EINVAL;
	}
	if (cap < (size_t)REMAPPR_DISPLAY_WIRE_MIN + d->len) {
		return -ENOSPC;
	}
	out[0] = d->slot;
	out[1] = d->flags;
	out[2] = d->len;
	memcpy(&out[REMAPPR_DISPLAY_WIRE_MIN], d->text, d->len);
	return (int)REMAPPR_DISPLAY_WIRE_MIN + d->len;
}

int remappr_display_decode(const uint8_t *in, size_t len,
			   struct remappr_display_data *d)
{
	uint8_t tlen;

	if (in == NULL || d == NULL) {
		return -EINVAL;
	}
	if (len < REMAPPR_DISPLAY_WIRE_MIN) {
		return -EINVAL; /* header truncated */
	}
	tlen = in[2];
	if (tlen > REMAPPR_DISPLAY_TEXT_MAX) {
		return -ENOSPC; /* text past the cap */
	}
	if (len < (size_t)REMAPPR_DISPLAY_WIRE_MIN + tlen) {
		return -EINVAL; /* length field overruns the buffer */
	}
	if (in[0] >= REMAPPR_DISPLAY_SLOTS) {
		return -EINVAL; /* unknown slot — no silent misbehavior (§36) */
	}
	d->slot = in[0];
	d->flags = in[1];
	d->len = tlen;
	memcpy(d->text, &in[REMAPPR_DISPLAY_WIRE_MIN], tlen);
	return 0;
}
