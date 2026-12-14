/*
 * Remappr RGB_SYNC wire codec (architecture plan §7, M10): the 9-byte body of
 * the downstream RGB_SYNC control frame. See lib/ui/include/remappr/rgb.h. Pure C,
 * little-endian, fully bounds-checked.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/rgb.h>

#include <errno.h>

int remappr_rgb_sync_encode(const struct remappr_rgb_sync *s,
			    uint8_t out[REMAPPR_RGB_SYNC_LEN])
{
	if (s == NULL || out == NULL) {
		return -EINVAL;
	}
	out[0] = s->effect;
	out[1] = s->hue;
	out[2] = s->sat;
	out[3] = s->val;
	out[4] = s->speed;
	out[5] = (uint8_t)(s->epoch_ms & 0xFFU);
	out[6] = (uint8_t)((s->epoch_ms >> 8) & 0xFFU);
	out[7] = (uint8_t)((s->epoch_ms >> 16) & 0xFFU);
	out[8] = (uint8_t)((s->epoch_ms >> 24) & 0xFFU);
	return (int)REMAPPR_RGB_SYNC_LEN;
}

int remappr_rgb_sync_decode(const uint8_t in[REMAPPR_RGB_SYNC_LEN],
			    struct remappr_rgb_sync *s)
{
	if (in == NULL || s == NULL) {
		return -EINVAL;
	}
	if (in[0] >= REMAPPR_RGB_EFFECT_COUNT) {
		return -EINVAL; /* unknown effect — no silent misbehavior (§36) */
	}
	s->effect = in[0];
	s->hue = in[1];
	s->sat = in[2];
	s->val = in[3];
	s->speed = in[4];
	s->epoch_ms = (uint32_t)in[5] | ((uint32_t)in[6] << 8) |
		      ((uint32_t)in[7] << 16) | ((uint32_t)in[8] << 24);
	return 0;
}
