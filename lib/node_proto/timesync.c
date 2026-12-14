/*
 * Remappr node-bus time synchronization (see lib/node_proto/include/remappr/node_timesync.h,
 * §23). Pure logic, wrap-safe u32 timestamp math — runs identically under the
 * node_bus subsystem and the cluster simulator and is unit-tested/fuzzed on
 * native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_timesync.h>
#include <remappr/byte_order.h>

/* ---- offset/delay computation (§23) -------------------------------------- */

int remappr_timesync_compute(uint32_t t1, uint32_t t2, uint32_t t3, uint32_t t4,
			     struct remappr_sync_sample *out)
{
	if (out == NULL) {
		return REMAPPR_NP_EINVAL;
	}

	/* Wrap-safe signed differences (each in (-2^31, 2^31)); the 64-bit sum
	 * avoids overflow when the raw clock offset is near a half-period. */
	int64_t d21 = (int32_t)(t2 - t1);
	int64_t d34 = (int32_t)(t3 - t4);

	out->offset_us = (int32_t)((d21 + d34) / 2);
	out->delay_us  = (int32_t)((d21 - d34) / 2);
	out->at_us     = t1 + (t4 - t1) / 2U;
	return REMAPPR_NP_OK;
}

/* ---- SYNC_REQ serde ------------------------------------------------------ */

int remappr_sync_req_encode(const struct remappr_sync_req *r,
			    uint8_t *out, size_t out_cap)
{
	if (r == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (out_cap < REMAPPR_SYNC_REQ_WIRE) {
		return REMAPPR_NP_ENOSPC;
	}
	wr_u32(&out[0], r->t1);
	return REMAPPR_SYNC_REQ_WIRE;
}

int remappr_sync_req_decode(const uint8_t *in, size_t len,
			    struct remappr_sync_req *r)
{
	if (in == NULL || r == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_SYNC_REQ_WIRE) {
		return REMAPPR_NP_ETOOSHORT;
	}
	r->t1 = rd_u32(&in[0]);
	return REMAPPR_NP_OK;
}

/* ---- SYNC_RESP serde ----------------------------------------------------- */

int remappr_sync_resp_encode(const struct remappr_sync_resp *r,
			     uint8_t *out, size_t out_cap)
{
	if (r == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (out_cap < REMAPPR_SYNC_RESP_WIRE) {
		return REMAPPR_NP_ENOSPC;
	}
	wr_u32(&out[0], r->t1);
	wr_u32(&out[4], r->t2);
	wr_u32(&out[8], r->t3);
	wr_u32(&out[12], (uint32_t)r->parent_root_offset);
	return REMAPPR_SYNC_RESP_WIRE;
}

int remappr_sync_resp_decode(const uint8_t *in, size_t len,
			     struct remappr_sync_resp *r)
{
	if (in == NULL || r == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_SYNC_RESP_WIRE) {
		return REMAPPR_NP_ETOOSHORT;
	}
	r->t1 = rd_u32(&in[0]);
	r->t2 = rd_u32(&in[4]);
	r->t3 = rd_u32(&in[8]);
	r->parent_root_offset = (int32_t)rd_u32(&in[12]);
	return REMAPPR_NP_OK;
}

/* ---- filter + chaining --------------------------------------------------- */

void remappr_timesync_init(struct remappr_timesync *ts)
{
	if (ts == NULL) {
		return;
	}
	ts->synced = false;
	ts->offset_to_parent = 0;
	ts->delay_to_parent = 0;
	ts->best_delay = INT32_MAX;
	ts->root_offset = 0;
	ts->gated_run = 0;
	ts->gated_min = INT32_MAX;
	ts->ref_us = 0;
	ts->rate_ppb = 0;
	ts->rate_seeded = false;
}

static int64_t timesync_clamp(int64_t v, int64_t lim)
{
	return (v > lim) ? lim : ((v < -lim) ? -lim : v);
}

/* The drift @p rate_ppb accumulates over @p dt_us (clamped to the trusted span). */
static int32_t timesync_drift(int32_t rate_ppb, int32_t dt_us)
{
	int64_t dt = timesync_clamp(dt_us, REMAPPR_TIMESYNC_RATE_MAX_DT_US);

	return (int32_t)(((int64_t)rate_ppb * dt) / 1000000000);
}

/* Fold a residual @p err_us seen @p dt_us after the last sample into the rate. */
static void timesync_fold_rate(struct remappr_timesync *ts, int32_t err_us, int32_t dt_us)
{
	int64_t slope = ((int64_t)err_us * 1000000000) / dt_us;
	int64_t rate = (int64_t)ts->rate_ppb + (ts->rate_seeded ? slope / 8 : slope);

	ts->rate_ppb = (int32_t)timesync_clamp(rate, REMAPPR_TIMESYNC_RATE_MAX_PPB);
	ts->rate_seeded = true;
}

/* 64-bit: the floor comes from the wire and may be near INT32_MAX, where 1.5x of
 * it would overflow a signed 32-bit sum. */
static bool timesync_over_ceiling(int32_t floor_us, int32_t delay_us)
{
	int64_t ceiling = (int64_t)floor_us + (floor_us >> 1) +
			  REMAPPR_TIMESYNC_DELAY_SLACK_US;

	return (int64_t)delay_us > ceiling;
}

/* Count one gated sample. The REFLOOR_RUN-th in a row adopts the run's smallest
 * delay as the new floor; returns true if @p delay_us passes against it. */
static bool timesync_refloor(struct remappr_timesync *ts, int32_t delay_us)
{
	if (ts->gated_run == 0U || delay_us < ts->gated_min) {
		ts->gated_min = delay_us;
	}
	if (++ts->gated_run < REMAPPR_TIMESYNC_REFLOOR_RUN) {
		return false;
	}
	ts->best_delay = ts->gated_min;
	ts->gated_run = 0;
	return !timesync_over_ceiling(ts->best_delay, delay_us);
}

bool remappr_timesync_update(struct remappr_timesync *ts,
			     const struct remappr_sync_sample *sample,
			     int32_t parent_root_offset)
{
	if (ts == NULL || sample == NULL) {
		return false;
	}

	/* §5.2 delay gate: an inconsistent (negative) or asymmetrically delayed
	 * sample carries a biased offset — reject it rather than poison the
	 * estimate. best_delay is the jitter floor; until the first sample seeds
	 * it (best_delay == INT32_MAX) only the negative-delay check applies. */
	if (sample->delay_us < 0) {
		return false;
	}
	if (ts->best_delay != INT32_MAX &&
	    timesync_over_ceiling(ts->best_delay, sample->delay_us) &&
	    !timesync_refloor(ts, sample->delay_us)) {
		return false;
	}
	ts->gated_run = 0;

	/* Filtered toward the root, so a relay's own drift to the root is part of
	 * the tracked rate. Sums are mod 2^32 like every clock in this domain (the
	 * parent's half is wire input, so a signed add could overflow). */
	const uint32_t sample_root = (uint32_t)sample->offset_us +
				     (uint32_t)parent_root_offset;

	if (!ts->synced) {
		ts->root_offset = (int32_t)sample_root;
		ts->synced = true;
	} else {
		const int32_t dt = (int32_t)(sample->at_us - ts->ref_us);
		const bool rate_ok = dt >= REMAPPR_TIMESYNC_RATE_MIN_DT_US &&
				     dt <= REMAPPR_TIMESYNC_RATE_MAX_DT_US;
		const uint32_t pred = (uint32_t)ts->root_offset +
				      (uint32_t)(rate_ok ? timesync_drift(ts->rate_ppb, dt) : 0);
		/* The residual is a difference of two clock offsets, so it wraps:
		 * an offset just past INT32_MAX is 1 us on, not 4e9 us back. Round
		 * the EMA step to nearest so integer truncation does not leave a
		 * standing error (a plain /4 stalls ~3 us short). */
		const int32_t err = (int32_t)(sample_root - pred);
		/* The first usable pair defines the line outright: its residual is
		 * all drift, so the offset takes all of it with the rate (a quarter
		 * would leave 3/4 for the next residual and overshoot the rate). */
		const bool seed = rate_ok && !ts->rate_seeded;
		const int64_t step = seed ? err : ((int64_t)err + (err >= 0 ? 2 : -2)) / 4;

		ts->root_offset = (int32_t)(pred + (uint32_t)(int32_t)step);
		if (rate_ok) {
			timesync_fold_rate(ts, err, dt);
		}
	}
	ts->ref_us = sample->at_us;
	ts->offset_to_parent = (int32_t)((uint32_t)ts->root_offset -
					 (uint32_t)parent_root_offset);

	ts->delay_to_parent = sample->delay_us;
	if (sample->delay_us < ts->best_delay) {
		ts->best_delay = sample->delay_us;
	}

	return true;
}

uint32_t remappr_timesync_to_root(const struct remappr_timesync *ts,
				  uint32_t local_ts)
{
	if (ts == NULL) {
		return local_ts;
	}
	const int32_t drift = timesync_drift(ts->rate_ppb, (int32_t)(local_ts - ts->ref_us));

	return local_ts + (uint32_t)ts->root_offset + (uint32_t)drift;
}
