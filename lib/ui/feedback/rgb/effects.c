/*
 * Remappr RGB effect engine — HSV color + the time-synced effect render
 * (architecture plan §7, M10). See lib/ui/include/remappr/rgb.h. Pure C, integer
 * only, deterministic across MCUs so a cluster renders one effect in phase.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/rgb.h>

/* 8-bit HSV -> RGB, the classic six-sector integer conversion. h wraps the hue
 * circle over 0..255 (43 ~= 256/6 per sector). */
struct remappr_rgb remappr_rgb_from_hsv(uint8_t h, uint8_t s, uint8_t v)
{
	struct remappr_rgb out;
	uint8_t region = h / 43U;
	uint8_t rem = (uint8_t)((h - region * 43U) * 6U); /* 0..255 within sector */
	uint8_t p = (uint8_t)((v * (255U - s)) / 255U);
	uint8_t q = (uint8_t)((v * (255U - ((s * rem) / 255U))) / 255U);
	uint8_t t = (uint8_t)((v * (255U - ((s * (255U - rem)) / 255U))) / 255U);

	switch (region) {
	case 0:  out = (struct remappr_rgb){v, t, p}; break;
	case 1:  out = (struct remappr_rgb){q, v, p}; break;
	case 2:  out = (struct remappr_rgb){p, v, t}; break;
	case 3:  out = (struct remappr_rgb){p, q, v}; break;
	case 4:  out = (struct remappr_rgb){t, p, v}; break;
	default: out = (struct remappr_rgb){v, p, q}; break;
	}
	return out;
}

/* Triangle wave 0..255: rises 0->255 then falls 255->0 over the 0..255 input. */
static uint8_t triangle(uint8_t x)
{
	return (x < 128U) ? (uint8_t)(x * 2U) : (uint8_t)((255U - x) * 2U);
}

/* Time phase counter, scaled by speed. delta_ms is (now - epoch); the low byte
 * drives the periodic effects, so the period shortens as speed rises. */
static uint32_t phase(uint32_t delta_ms, uint8_t speed)
{
	return (delta_ms * (uint32_t)(speed + 1U)) >> 6;
}

struct remappr_rgb remappr_rgb_render(const struct remappr_rgb_sync *s,
				      uint16_t index, uint16_t count,
				      uint32_t now_ms)
{
	const struct remappr_rgb off = {0, 0, 0};

	if (s == NULL || count == 0U || index >= count) {
		return off;
	}

	uint32_t delta = now_ms - s->epoch_ms; /* unsigned wrap is intentional */

	switch (s->effect) {
	case REMAPPR_RGB_OFF:
		return off;

	case REMAPPR_RGB_SOLID:
		return remappr_rgb_from_hsv(s->hue, s->sat, s->val);

	case REMAPPR_RGB_BREATHING: {
		uint8_t ph = (uint8_t)phase(delta, s->speed);
		uint8_t bright = (uint8_t)((s->val * triangle(ph)) / 255U);

		return remappr_rgb_from_hsv(s->hue, s->sat, bright);
	}

	case REMAPPR_RGB_RAINBOW: {
		/* Hue spread across the strip, scrolling over time. */
		uint8_t spatial = (uint8_t)(((uint32_t)index * 256U) / count);
		uint8_t hue = (uint8_t)(s->hue + spatial + (uint8_t)phase(delta, s->speed));

		return remappr_rgb_from_hsv(hue, s->sat, s->val);
	}

	case REMAPPR_RGB_CYCLE: {
		uint8_t hue = (uint8_t)(s->hue + (uint8_t)phase(delta, s->speed));

		return remappr_rgb_from_hsv(hue, s->sat, s->val);
	}

	case REMAPPR_RGB_GRADIENT: {
		/* Static hue ramp (up to ~quarter circle) across the strip. */
		uint16_t span = (count > 1U) ? (uint16_t)(count - 1U) : 1U;
		uint8_t hue = (uint8_t)(s->hue + (uint8_t)(((uint32_t)index * 64U) / span));

		return remappr_rgb_from_hsv(hue, s->sat, s->val);
	}

	default:
		return off;
	}
}
