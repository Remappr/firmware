/*
 * Remappr node-bus time synchronization (architecture plan §23). Pure C, no
 * allocation — the fuzzable PTP-style core the node_bus subsystem and cluster
 * simulator drive. Timestamps are free-running 1 MHz-domain u32 ticks (NEVER
 * the millisecond uptime counter, §23); differences are wrap-safe.
 *
 * Per-hop two-way exchange between a node and its upstream parent:
 *
 *   t1 = child sends SYNC_REQ        (child clock)
 *   t2 = parent receives it          (parent clock)
 *   t3 = parent sends SYNC_RESP      (parent clock)
 *   t4 = child receives it           (child clock)
 *
 *   offset = ((t2 - t1) + (t3 - t4)) / 2     // parent - child
 *   delay  = ((t2 - t1) - (t3 - t4)) / 2     // one-way link delay
 *
 * `offset` is added to a local timestamp to move it into the parent's clock
 * domain. Offsets chain hop-by-hop toward the root: a node's offset-to-root is
 * its offset-to-parent plus the parent's offset-to-root (carried in SYNC_RESP).
 *
 * The two crystals (or RC oscillators) never run at quite the same rate, so the
 * offset is a ramp, not a constant: two bench STM32s drift ~400 ppm, 400 us per
 * second. The filter therefore tracks the rate too and extrapolates between
 * exchanges; an offset-only average trails a ramp by (1/alpha - 1) steps and
 * read every forwarded stamp ~1.2 ms old.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_TIMESYNC_H_
#define REMAPPR_NODE_TIMESYNC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/node_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- one offset/delay measurement ---------------------------------------- */

struct remappr_sync_sample {
	int32_t offset_us; /* parent - child (add to local to reach parent clock) */
	int32_t delay_us;  /* one-way link delay (always >= 0 for a sane exchange) */
	uint32_t at_us;    /* child-clock midpoint of the exchange (t1..t4): the
			    * instant the offset was measured at */
};

/**
 * Compute offset + delay from the four exchange timestamps (§23). All inputs are
 * wrap-safe u32 ticks. @return REMAPPR_NP_OK, or REMAPPR_NP_EINVAL if @p out is
 * NULL. A negative computed delay (clock ran backwards / bad stamps) is reported
 * as-is so the caller can reject the sample.
 */
int remappr_timesync_compute(uint32_t t1, uint32_t t2, uint32_t t3, uint32_t t4,
			     struct remappr_sync_sample *out);

/* ---- SYNC_REQ / SYNC_RESP payloads (CONTROL type REMAPPR_PKT_TIME_SYNC) --- *
 * Disambiguated by length: a 4-byte payload is a REQ, a 16-byte payload a RESP.
 */
#define REMAPPR_SYNC_REQ_WIRE  4
#define REMAPPR_SYNC_RESP_WIRE 16

struct remappr_sync_req {
	uint32_t t1; /* child's TX timestamp */
};

struct remappr_sync_resp {
	uint32_t t1;                /* echoed child TX timestamp */
	uint32_t t2;                /* parent RX timestamp */
	uint32_t t3;                /* parent TX timestamp */
	int32_t  parent_root_offset; /* parent's offset to the root (for chaining) */
};

int remappr_sync_req_encode(const struct remappr_sync_req *r,
			    uint8_t *out, size_t out_cap);
int remappr_sync_req_decode(const uint8_t *in, size_t len,
			    struct remappr_sync_req *r);
int remappr_sync_resp_encode(const struct remappr_sync_resp *r,
			     uint8_t *out, size_t out_cap);
int remappr_sync_resp_decode(const uint8_t *in, size_t len,
			     struct remappr_sync_resp *r);

/* ==========================================================================
 * Per-parent sync filter + root-clock chaining
 * ========================================================================== */

struct remappr_timesync {
	bool    synced;            /* at least one sample applied */
	int32_t offset_to_parent;  /* filtered parent - child */
	int32_t delay_to_parent;   /* last one-way delay */
	int32_t best_delay;        /* smallest delay observed (jitter floor) */
	int32_t root_offset;       /* root - child (add to local to reach root) */
	uint8_t gated_run;         /* consecutive samples the delay gate rejected */
	int32_t gated_min;         /* smallest delay within that run */
	uint32_t ref_us;           /* child-clock instant root_offset refers to */
	int32_t rate_ppb;          /* root-vs-child drift, parts per billion */
	bool    rate_seeded;       /* a first sample pair has set rate_ppb */
};

/** Reset to unsynced. Call on (re)join and on resync windows (§23). */
void remappr_timesync_init(struct remappr_timesync *ts);

/* §5.2 delay gate: remappr_timesync_update rejects a sample whose one-way delay
 * exceeds 1.5x the smallest delay yet observed plus this slack (us). Sized above
 * worst-case per-hop link jitter but far below a burst-induced multi-ms skew, so
 * a SYNC_RESP queued behind a config-sync burst — which biases the computed
 * offset by ~half the excess delay — is dropped rather than folded. */
#define REMAPPR_TIMESYNC_DELAY_SLACK_US 250

/* The floor is a running minimum, so one lucky early sample, or a link whose
 * steady delay has since risen (another frame queued ahead of every SYNC_REQ),
 * would gate every later sample and freeze the offset while the two clocks
 * drift apart. After this many consecutive gated samples the floor is
 * re-learned from the smallest delay of that run. */
#define REMAPPR_TIMESYNC_REFLOOR_RUN 8

/* Rate tracking. A sample pair closer than MIN_DT says little about the rate
 * (jitter dominates) and one further apart than MAX_DT is too stale to trust, so
 * neither updates rate_ppb; MAX_DT also bounds how far remappr_timesync_to_root
 * extrapolates. A computed rate beyond RATE_MAX (5 %, far past any crystal or
 * trimmed RC) is clamped. */
#define REMAPPR_TIMESYNC_RATE_MIN_DT_US 100000
#define REMAPPR_TIMESYNC_RATE_MAX_DT_US 30000000
#define REMAPPR_TIMESYNC_RATE_MAX_PPB   50000000

/**
 * Fold a new sample into the root-offset estimate and rechain it against the
 * parent's advertised @p parent_root_offset (the root itself uses offset 0).
 * Once synced the estimate is first carried forward by the tracked rate to the
 * sample's @c at_us, then moves a quarter of the residual (alpha = 1/4); the
 * rate takes the residual's slope, 1/8 of it. The first usable pair seeds both
 * outright (offset and rate take the whole residual). A
 * sample whose @c at_us is not REMAPPR_TIMESYNC_RATE_MIN_DT_US..MAX_DT_US after
 * the previous one folds as a plain EMA step. Residuals are mod 2^32, like the
 * clocks. @p sample must be non-NULL.
 *
 * §5.2 hardening — the sample is delay-gated: a negative one-way delay (clock ran
 * backwards / inconsistent stamps) or a delay far above the observed floor (see
 * REMAPPR_TIMESYNC_DELAY_SLACK_US) is rejected and nothing is folded, leaving the
 * estimate untouched. The first sample seeds the floor and, given a non-negative
 * delay, is always taken. REMAPPR_TIMESYNC_REFLOOR_RUN gated samples in a row
 * re-learn the floor, so a lasting rise in delay cannot starve the filter.
 * @return true if the sample was accepted, false if gated.
 */
bool remappr_timesync_update(struct remappr_timesync *ts,
			     const struct remappr_sync_sample *sample,
			     int32_t parent_root_offset);

/** Convert a local 1 MHz timestamp into the root clock domain, extrapolating
 *  the tracked rate from the last sample (at most
 *  REMAPPR_TIMESYNC_RATE_MAX_DT_US either side of it). */
uint32_t remappr_timesync_to_root(const struct remappr_timesync *ts,
				  uint32_t local_ts);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_TIMESYNC_H_ */
