/*
 * Remappr RGB effect engine + RGB_SYNC codec (architecture plan §7, M10).
 *
 * Cluster-wide RGB is synced by STATE, not by pixels: the main floods a
 * RGB_SYNC control frame carrying {effect id, parameters, epoch clock} and
 * every node renders the effect locally, in phase — per-LED streaming would
 * saturate the node bus (§7). Because the render is a pure function of the
 * shared epoch clock (§9 TIME_SYNC) and the LED's position, two nodes given
 * the same RGB_SYNC + the same synced time produce identical frames.
 *
 * Pure C, no Zephyr dependency, no allocation, no floating point — the
 * native_sim-tested core under the §M10 RGB driver (the LED-strip glue is a
 * separate subsystem). Crypto/transport are elsewhere; this lays out colors
 * and the 9-byte wire body only.
 *
 * Serialization rule (§12 applies bus-wide): little-endian, field-by-field;
 * structs are never cast to the wire.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_RGB_H_
#define REMAPPR_RGB_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A rendered pixel — 8-bit per channel, the WS2812-class native order is
 *  applied by the driver, not here (this is logical RGB). */
struct remappr_rgb {
	uint8_t r;
	uint8_t g;
	uint8_t b;
};

/**
 * Synced effect catalog. IDs are frozen wire values (RGB_SYNC body byte 0) —
 * append only, never renumber. Every effect here renders purely from the epoch
 * clock + LED position so the whole cluster stays in phase; input-reactive
 * effects (typing ripples) are NOT here — they cannot be derived from time
 * alone and would need a different, per-node-state path.
 */
enum remappr_rgb_effect {
	REMAPPR_RGB_OFF       = 0x00, /* all pixels dark */
	REMAPPR_RGB_SOLID     = 0x01, /* uniform hue/sat/val */
	REMAPPR_RGB_BREATHING = 0x02, /* uniform hue, brightness pulses */
	REMAPPR_RGB_RAINBOW   = 0x03, /* hue spread across the strip, scrolling */
	REMAPPR_RGB_CYCLE     = 0x04, /* uniform, hue cycles over time */
	REMAPPR_RGB_GRADIENT  = 0x05, /* static hue ramp across the strip */
	REMAPPR_RGB_EFFECT_COUNT,
};

/**
 * The cluster-synced RGB state (§7 RGB_SYNC payload). @p epoch_ms is a
 * timestamp on the cluster's shared clock (§9); render() phases every
 * time-varying effect against (now_ms - epoch_ms), so a freshly-joined node
 * snaps into phase as soon as it has the same RGB_SYNC and synced time.
 */
struct remappr_rgb_sync {
	uint8_t  effect; /* enum remappr_rgb_effect */
	uint8_t  hue;    /* 0..255 base hue */
	uint8_t  sat;    /* 0..255 saturation */
	uint8_t  val;    /* 0..255 master brightness */
	uint8_t  speed;  /* 0 = slowest, 255 = fastest (effect-relative) */
	uint32_t epoch_ms;
};

/** RGB_SYNC wire body length: effect+hue+sat+val+speed (5) + epoch u32 (4). */
#define REMAPPR_RGB_SYNC_LEN 9U

/* ---- color ---------------------------------------------------------------- */

/**
 * 8-bit HSV → RGB. @p h wraps the full hue circle over 0..255 (not degrees);
 * @p s, @p v are 0..255. Integer-only, deterministic across MCUs.
 */
struct remappr_rgb remappr_rgb_from_hsv(uint8_t h, uint8_t s, uint8_t v);

/* ---- effect render -------------------------------------------------------- */

/**
 * Render LED @p index of a @p count-pixel strip for sync state @p s at cluster
 * time @p now_ms. Deterministic: equal (s, index, count, now_ms) → equal color
 * on any node. @p count 0 or @p index >= count yields a dark pixel.
 */
struct remappr_rgb remappr_rgb_render(const struct remappr_rgb_sync *s,
				      uint16_t index, uint16_t count,
				      uint32_t now_ms);

/* ---- RGB_SYNC codec ------------------------------------------------------- */

/**
 * Encode @p s into the 9-byte RGB_SYNC body @p out (little-endian epoch).
 * @return REMAPPR_RGB_SYNC_LEN, or a negative errno on a NULL argument.
 */
int remappr_rgb_sync_encode(const struct remappr_rgb_sync *s,
			    uint8_t out[REMAPPR_RGB_SYNC_LEN]);

/**
 * Decode a 9-byte RGB_SYNC body @p in into @p s. Rejects an effect id at or
 * past REMAPPR_RGB_EFFECT_COUNT.
 * @return 0 on success, negative errno on a NULL arg or unknown effect.
 */
int remappr_rgb_sync_decode(const uint8_t in[REMAPPR_RGB_SYNC_LEN],
			    struct remappr_rgb_sync *s);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RGB_H_ */
