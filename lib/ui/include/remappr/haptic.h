/*
 * Remappr haptic feedback — HAPTIC_TRIGGER codec + pure pattern engine
 * (architecture plan §7, M10d). A node's local actuator (LRA/ERM via PWM) is
 * driven by a flooded HAPTIC_TRIGGER downstream verb: the main (or an event
 * source) floods {effect, intensity, duration} and every addressed node renders
 * the same amplitude envelope locally.
 *
 * Pure C, no Zephyr dependency, no allocation, no floating point — the envelope
 * is a deterministic function of the elapsed time since the trigger, so it is
 * native_sim-testable and the driver glue (subsys/remappr/ui/haptic) just samples
 * it each tick onto a PWM channel.
 *
 * Serialization rule (§12 applies bus-wide): little-endian, field-by-field;
 * structs are never cast to the wire.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HAPTIC_H_
#define REMAPPR_HAPTIC_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Haptic effect catalog. IDs are frozen wire values (HAPTIC_TRIGGER body byte
 * 0) — append only, never renumber. Each effect is a pure amplitude envelope
 * over the trigger's lifetime.
 */
enum remappr_haptic_effect {
	REMAPPR_HAPTIC_NONE         = 0x00, /* silence */
	REMAPPR_HAPTIC_CLICK        = 0x01, /* one short full-amplitude pulse */
	REMAPPR_HAPTIC_DOUBLE_CLICK = 0x02, /* two short pulses with a gap */
	REMAPPR_HAPTIC_BUZZ         = 0x03, /* steady amplitude for the duration */
	REMAPPR_HAPTIC_RAMP         = 0x04, /* linear ramp up over the duration */
	REMAPPR_HAPTIC_EFFECT_COUNT,
};

/** A single pulse width (ms) for click-class effects. */
#define REMAPPR_HAPTIC_PULSE_MS  12U
/** Gap between the two pulses of a double-click (ms). */
#define REMAPPR_HAPTIC_GAP_MS    60U

/** Decoded HAPTIC_TRIGGER (§7 payload). Host representation — not the wire. */
struct remappr_haptic_trigger {
	uint8_t  effect;      /* enum remappr_haptic_effect */
	uint8_t  intensity;   /* 0..255 peak amplitude scale */
	uint16_t duration_ms; /* effect-relative total (BUZZ/RAMP); 0 = effect default */
};

/** HAPTIC_TRIGGER wire body length: effect + intensity + duration u16. */
#define REMAPPR_HAPTIC_TRIGGER_LEN 4U

/* ---- pattern engine ------------------------------------------------------- */

/**
 * Total active lifetime of @p t in ms — past this, amplitude() is always 0 and
 * the driver may stop sampling. Click-class effects have a fixed span; BUZZ/RAMP
 * use @p t->duration_ms (falling back to a sane default when it is 0).
 */
uint32_t remappr_haptic_duration(const struct remappr_haptic_trigger *t);

/**
 * Amplitude (0..255) of effect @p t at @p elapsed_ms since the trigger fired.
 * Deterministic: equal (t, elapsed_ms) → equal amplitude on any node. Returns 0
 * for NONE, an unknown effect, or once @p elapsed_ms reaches the duration.
 */
uint8_t remappr_haptic_amplitude(const struct remappr_haptic_trigger *t,
				 uint32_t elapsed_ms);

/* ---- HAPTIC_TRIGGER codec ------------------------------------------------- */

/**
 * Encode @p t into the 4-byte HAPTIC_TRIGGER body @p out (little-endian
 * duration). @return REMAPPR_HAPTIC_TRIGGER_LEN, or a negative errno on a NULL
 * argument.
 */
int remappr_haptic_encode(const struct remappr_haptic_trigger *t,
			  uint8_t out[REMAPPR_HAPTIC_TRIGGER_LEN]);

/**
 * Decode a 4-byte HAPTIC_TRIGGER body @p in into @p t. Rejects an effect id at
 * or past REMAPPR_HAPTIC_EFFECT_COUNT. @return 0, negative errno on a NULL arg
 * or unknown effect.
 */
int remappr_haptic_decode(const uint8_t in[REMAPPR_HAPTIC_TRIGGER_LEN],
			  struct remappr_haptic_trigger *t);

/**
 * The trigger an &haptic key fires (REMAPPR_BH_PERIPHERAL kind HAPTIC, §5.2-J):
 * the verb's @p code is the effect, at full intensity and the effect's own
 * length. @return 0, or -EINVAL on a NULL @p t or an effect at or past
 * REMAPPR_HAPTIC_EFFECT_COUNT.
 */
int remappr_haptic_from_key(uint16_t code, struct remappr_haptic_trigger *t);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HAPTIC_H_ */
