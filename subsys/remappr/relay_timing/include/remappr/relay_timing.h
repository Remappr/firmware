/*
 * Relayed control request timing (docs/plans/link-speed-plan.md S3): per-leg
 * latency counters for one app -> dongle -> node -> dongle -> app request, so
 * the relay floor can be split into its legs. Each device counts the legs it
 * sees, on its own clock; COMMON GET_RELAY_TIMING (0x55) serves them, and the
 * coprocessor, which serves no control verbs, logs its legs on its console.
 *
 * CONFIG_REMAPPR_RELAY_TIMING (off in release images); without it every call
 * below is an inline no-op, so call sites need no #if.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RELAY_TIMING_H_
#define REMAPPR_RELAY_TIMING_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/cluster_latency.h> /* struct remappr_lat_hist, log2 µs buckets */

#ifdef __cplusplus
extern "C" {
#endif

/** The legs of one relayed request, in order (wire-frozen ids). */
enum remappr_relay_leg {
	/** dongle: host request taken off the USB queue -> downlink HW-ACKed */
	REMAPPR_RELAY_LEG_DONGLE_DOWN = 1,
	/** node radio: request decrypted -> clocked out to the main MCU over SPI */
	REMAPPR_RELAY_LEG_NODE_RX     = 2,
	/** node: request in -> reply handed to the radio (dispatch + SPI back) */
	REMAPPR_RELAY_LEG_DISPATCH    = 3,
	/** node radio: reply handed in -> uplink HW-ACKed by the dongle */
	REMAPPR_RELAY_LEG_NODE_TX     = 4,
	/** dongle: reply uplink received -> host read it over USB */
	REMAPPR_RELAY_LEG_DONGLE_UP   = 5,
	REMAPPR_RELAY_LEG_COUNT,
};

/** One leg's counters. n stops at UINT16_MAX; min_us is 0 while n == 0. */
struct remappr_relay_timing {
	uint16_t n;
	uint32_t min_us;
	uint32_t max_us;
	uint64_t sum_us;
	struct remappr_lat_hist hist;
};

/** GET_RELAY_TIMING arg: u8 leg | u8 flags. */
#define REMAPPR_RELAY_TIMING_ARG_LEN    2U
#define REMAPPR_RELAY_TIMING_FLAG_CLEAR (1U << 0) /* zero the leg after reading */
#define REMAPPR_RELAY_TIMING_VERSION    1U
/** Reply: u8 version | u8 leg | u16 n | u32 min_us | u32 mean_us | u32 max_us |
 *  u16 hist[REMAPPR_LAT_BUCKETS], little-endian. */
#define REMAPPR_RELAY_TIMING_LEN        (16U + 2U * REMAPPR_LAT_BUCKETS)

#if defined(CONFIG_REMAPPR_RELAY_TIMING)

/** A start stamp (cycle counter, never 0). */
uint32_t remappr_relay_timing_stamp(void);

/** Count @p leg from @p stamp to now; a 0 stamp (none taken) counts nothing. */
void remappr_relay_timing_end(uint8_t leg, uint32_t stamp);

/** Count @p us for @p leg (out-of-range legs are ignored). */
void remappr_relay_timing_add(uint8_t leg, uint32_t us);

/** Copy @p leg's counters into @p out, zeroing them when @p clear. Returns 0,
 *  or -EINVAL for a leg outside 1..REMAPPR_RELAY_LEG_COUNT-1. */
int remappr_relay_timing_get(uint8_t leg, struct remappr_relay_timing *out,
			     bool clear);

/** Encode the GET_RELAY_TIMING reply for @p leg into @p buf. Returns its
 *  length, or 0 when @p cap is short or @p leg is out of range. */
size_t remappr_relay_timing_encode(uint8_t leg, bool clear, uint8_t *buf,
				   size_t cap);

#else

static inline uint32_t remappr_relay_timing_stamp(void)
{
	return 0U;
}

static inline void remappr_relay_timing_end(uint8_t leg, uint32_t stamp)
{
	(void)leg;
	(void)stamp;
}

#endif /* CONFIG_REMAPPR_RELAY_TIMING */

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RELAY_TIMING_H_ */
