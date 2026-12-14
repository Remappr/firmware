/*
 * Remappr HAPTIC_TRIGGER wire codec (architecture plan §7, M10d): the 4-byte
 * body of the downstream HAPTIC_TRIGGER control frame. See
 * lib/ui/include/remappr/haptic.h. Pure C, little-endian, fully bounds-checked.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/haptic.h>

#include <errno.h>

int remappr_haptic_encode(const struct remappr_haptic_trigger *t,
			  uint8_t out[REMAPPR_HAPTIC_TRIGGER_LEN])
{
	if (t == NULL || out == NULL) {
		return -EINVAL;
	}
	out[0] = t->effect;
	out[1] = t->intensity;
	out[2] = (uint8_t)(t->duration_ms & 0xFFU);
	out[3] = (uint8_t)((t->duration_ms >> 8) & 0xFFU);
	return (int)REMAPPR_HAPTIC_TRIGGER_LEN;
}

int remappr_haptic_decode(const uint8_t in[REMAPPR_HAPTIC_TRIGGER_LEN],
			  struct remappr_haptic_trigger *t)
{
	if (in == NULL || t == NULL) {
		return -EINVAL;
	}
	if (in[0] >= REMAPPR_HAPTIC_EFFECT_COUNT) {
		return -EINVAL; /* unknown effect — no silent misbehavior (§36) */
	}
	t->effect = in[0];
	t->intensity = in[1];
	t->duration_ms = (uint16_t)((uint16_t)in[2] | ((uint16_t)in[3] << 8));
	return 0;
}

int remappr_haptic_from_key(uint16_t code, struct remappr_haptic_trigger *t)
{
	if (t == NULL || code >= REMAPPR_HAPTIC_EFFECT_COUNT) {
		return -EINVAL; /* unknown effect — no silent misbehavior (§36) */
	}
	*t = (struct remappr_haptic_trigger){
		.effect = (uint8_t)code,
		.intensity = UINT8_MAX,
		.duration_ms = 0U, /* the effect's own length */
	};
	return 0;
}
