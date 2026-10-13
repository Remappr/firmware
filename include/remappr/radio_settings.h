/*
 * Remappr radio settings: the user-tunable knobs of a node's 2.4 GHz link
 * (device-config plan, step 2).
 *
 * One struct and one 8-byte wire form shared by the three places that carry
 * them, so they cannot drift:
 *   - the config blob's TBL_RADIO (lib/config_blob, decode_radio.c);
 *   - remappr_radio_apply_settings() (remappr/radio.h);
 *   - the SPI link's SET_RADIO_CONFIG payload, which the main MCU sends to a
 *     radio coprocessor after every link negotiation (the coprocessor has no
 *     config store of its own).
 *
 * Wire form (little-endian), 8 bytes:
 *   u16 set             ; REMAPPR_RADIO_SET_* bitmask (unknown bits ignored)
 *   u8  flags           ; bit0 auto-pair
 *   u8  input_repeats   ; sends per input change, 1..8
 *   u16 keepalive_ms    ; idle re-send period, 20..1000
 *   u16 beacon_loss_ms  ; no dongle beacon for this long -> link lost, 200..10000
 *
 * Every field is optional: a clear `set` bit keeps the build default
 * (CONFIG_REMAPPR_RADIO_AUTOPAIR and the REMAPPR_*_DEFAULT values), so a config
 * carries only what the user changed and an all-clear struct means "defaults".
 *
 * The keepalive must stay below the dongle's failsafe (TBL_DONGLE, default
 * 100 ms) with room for one lost frame, or a key held without change is
 * released by the dongle. That is a cross-device rule the node cannot check.
 *
 * Deliberately NOT here: the TDMA timing and the channel seed. The dongle and
 * every node must agree on them, so they stay build-time.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_RADIO_SETTINGS_H_
#define REMAPPR_RADIO_SETTINGS_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/byte_order.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_RADIO_SETTINGS_LEN 8U

#define REMAPPR_RADIO_SET_AUTO_PAIR     (1U << 0)
#define REMAPPR_RADIO_SET_KEEPALIVE     (1U << 1)
#define REMAPPR_RADIO_SET_INPUT_REPEATS (1U << 2)
#define REMAPPR_RADIO_SET_BEACON_LOSS   (1U << 3)

#define REMAPPR_RADIO_FLAG_AUTO_PAIR 0x01U

/* Accepted ranges (a set field outside them is refused). The keepalive floor
 * keeps the device's own TX flips from deafening it to the beacons (see
 * REMAPPR_RADIO_KEEPALIVE_US_DEFAULT); the beacon-loss floor rides out the
 * ~230-330 ms hop-rendezvous gaps (see REMAPPR_LINK_BEACON_LOSS_US_DEFAULT). */
#define REMAPPR_RADIO_INPUT_REPEATS_MIN  1U
#define REMAPPR_RADIO_INPUT_REPEATS_MAX  8U
#define REMAPPR_RADIO_KEEPALIVE_MIN_MS   20U
#define REMAPPR_RADIO_KEEPALIVE_MAX_MS   1000U
#define REMAPPR_RADIO_BEACON_LOSS_MIN_MS 200U
#define REMAPPR_RADIO_BEACON_LOSS_MAX_MS 10000U

/** Radio settings. Only the fields whose REMAPPR_RADIO_SET_* bit is in
 *  @ref set are meaningful; a decoded struct has the rest zeroed. */
struct remappr_radio_settings {
	uint16_t set;
	bool     auto_pair;
	uint8_t  input_repeats;
	uint16_t keepalive_ms;
	uint16_t beacon_loss_ms;
};

static inline bool remappr_radio_settings_field_ok(uint16_t set, uint16_t bit,
						   uint32_t v, uint32_t min,
						   uint32_t max)
{
	return (set & bit) == 0U || (v >= min && v <= max);
}

/** True if every set field of @p s is inside its range. */
static inline bool remappr_radio_settings_valid(const struct remappr_radio_settings *s)
{
	return remappr_radio_settings_field_ok(s->set, REMAPPR_RADIO_SET_INPUT_REPEATS,
					       s->input_repeats,
					       REMAPPR_RADIO_INPUT_REPEATS_MIN,
					       REMAPPR_RADIO_INPUT_REPEATS_MAX) &&
	       remappr_radio_settings_field_ok(s->set, REMAPPR_RADIO_SET_KEEPALIVE,
					       s->keepalive_ms,
					       REMAPPR_RADIO_KEEPALIVE_MIN_MS,
					       REMAPPR_RADIO_KEEPALIVE_MAX_MS) &&
	       remappr_radio_settings_field_ok(s->set, REMAPPR_RADIO_SET_BEACON_LOSS,
					       s->beacon_loss_ms,
					       REMAPPR_RADIO_BEACON_LOSS_MIN_MS,
					       REMAPPR_RADIO_BEACON_LOSS_MAX_MS);
}

/** Write @p s in the 8-byte wire form. Unset fields go out as zero. */
static inline void remappr_radio_settings_put(uint8_t out[REMAPPR_RADIO_SETTINGS_LEN],
					      const struct remappr_radio_settings *s)
{
	const uint16_t set = s->set;

	wr_u16(&out[0], set);
	out[2] = ((set & REMAPPR_RADIO_SET_AUTO_PAIR) && s->auto_pair)
			 ? REMAPPR_RADIO_FLAG_AUTO_PAIR
			 : 0U;
	out[3] = (set & REMAPPR_RADIO_SET_INPUT_REPEATS) ? s->input_repeats : 0U;
	wr_u16(&out[4], (set & REMAPPR_RADIO_SET_KEEPALIVE) ? s->keepalive_ms : 0U);
	wr_u16(&out[6], (set & REMAPPR_RADIO_SET_BEACON_LOSS) ? s->beacon_loss_ms : 0U);
}

/**
 * Read the 8-byte wire form into @p out, zeroing the fields the set mask does
 * not name. @return true, or false (and @p out zeroed) when a set field is out
 * of range.
 */
static inline bool remappr_radio_settings_get(const uint8_t in[REMAPPR_RADIO_SETTINGS_LEN],
					      struct remappr_radio_settings *out)
{
	const uint16_t set = rd_u16(&in[0]);
	const struct remappr_radio_settings s = {
		.set = set,
		.auto_pair = (set & REMAPPR_RADIO_SET_AUTO_PAIR) != 0U &&
			     (in[2] & REMAPPR_RADIO_FLAG_AUTO_PAIR) != 0U,
		.input_repeats = (set & REMAPPR_RADIO_SET_INPUT_REPEATS) ? in[3] : 0U,
		.keepalive_ms = (set & REMAPPR_RADIO_SET_KEEPALIVE) ? rd_u16(&in[4]) : 0U,
		.beacon_loss_ms =
			(set & REMAPPR_RADIO_SET_BEACON_LOSS) ? rd_u16(&in[6]) : 0U,
	};

	*out = (struct remappr_radio_settings){0};
	if (!remappr_radio_settings_valid(&s)) {
		return false;
	}
	*out = s;
	return true;
}

/**
 * Canonicalize @p in into @p out: zero the fields the set mask does not name
 * and check the ranges, exactly as a round trip through the wire form would.
 * @p in NULL yields all defaults. @return false (and @p out zeroed) when a set
 * field is out of range.
 */
static inline bool remappr_radio_settings_normalize(const struct remappr_radio_settings *in,
						    struct remappr_radio_settings *out)
{
	uint8_t w[REMAPPR_RADIO_SETTINGS_LEN];

	if (in == NULL) {
		*out = (struct remappr_radio_settings){0};
		return true;
	}
	remappr_radio_settings_put(w, in);
	return remappr_radio_settings_get(w, out);
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RADIO_SETTINGS_H_ */
