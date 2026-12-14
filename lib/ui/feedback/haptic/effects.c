/*
 * Remappr haptic pattern engine (architecture plan §7, M10d): the pure
 * amplitude envelope for each effect in enum remappr_haptic_effect. See
 * lib/ui/include/remappr/haptic.h. Integer-only, deterministic, no allocation — the
 * driver samples amplitude() each tick onto a PWM channel.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/haptic.h>

/* Defaults for effects whose span is not pinned by an explicit duration_ms. */
#define HAPTIC_BUZZ_DEFAULT_MS  100U
#define HAPTIC_RAMP_DEFAULT_MS  200U

uint32_t remappr_haptic_duration(const struct remappr_haptic_trigger *t)
{
	if (t == NULL) {
		return 0;
	}
	switch (t->effect) {
	case REMAPPR_HAPTIC_CLICK:
		return REMAPPR_HAPTIC_PULSE_MS;
	case REMAPPR_HAPTIC_DOUBLE_CLICK:
		return REMAPPR_HAPTIC_PULSE_MS + REMAPPR_HAPTIC_GAP_MS +
		       REMAPPR_HAPTIC_PULSE_MS;
	case REMAPPR_HAPTIC_BUZZ:
		return t->duration_ms ? t->duration_ms : HAPTIC_BUZZ_DEFAULT_MS;
	case REMAPPR_HAPTIC_RAMP:
		return t->duration_ms ? t->duration_ms : HAPTIC_RAMP_DEFAULT_MS;
	default: /* NONE / unknown */
		return 0;
	}
}

uint8_t remappr_haptic_amplitude(const struct remappr_haptic_trigger *t,
				 uint32_t elapsed_ms)
{
	uint32_t total;

	if (t == NULL || t->effect == REMAPPR_HAPTIC_NONE ||
	    t->effect >= REMAPPR_HAPTIC_EFFECT_COUNT) {
		return 0;
	}

	total = remappr_haptic_duration(t);
	if (total == 0 || elapsed_ms >= total) {
		return 0; /* finished — driver may stop sampling */
	}

	switch (t->effect) {
	case REMAPPR_HAPTIC_CLICK:
		return t->intensity;
	case REMAPPR_HAPTIC_DOUBLE_CLICK:
		/* On during pulse 1 and pulse 2, silent across the gap. */
		if (elapsed_ms < REMAPPR_HAPTIC_PULSE_MS) {
			return t->intensity;
		}
		if (elapsed_ms < REMAPPR_HAPTIC_PULSE_MS + REMAPPR_HAPTIC_GAP_MS) {
			return 0;
		}
		return t->intensity;
	case REMAPPR_HAPTIC_BUZZ:
		return t->intensity;
	case REMAPPR_HAPTIC_RAMP:
		/* Linear 0 -> intensity across the span. */
		return (uint8_t)(((uint32_t)t->intensity * elapsed_ms) / total);
	default:
		return 0;
	}
}
