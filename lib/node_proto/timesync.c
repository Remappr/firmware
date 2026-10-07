/*
 * Remappr node-bus time synchronization (see include/remappr/node_timesync.h,
 * §23). Pure logic, wrap-safe u32 timestamp math — runs identically under the
 * node_bus subsystem and the cluster simulator and is unit-tested/fuzzed on
 * native_sim.
 *
 * SPDX-License-Identifier: Apache-2.0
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

	if (!ts->synced) {
		ts->offset_to_parent = sample->offset_us;
		ts->synced = true;
	} else {
		/* EMA, alpha = 1/4: smooths jitter while tracking drift. Round
		 * the step to nearest so integer truncation does not leave a
		 * standing offset error (a plain /4 stalls ~3 us short). The delta
		 * of two wire-derived int32 offsets needs 33 bits; the step, a
		 * quarter of it, fits back in 32. */
		int64_t delta = (int64_t)sample->offset_us - ts->offset_to_parent;
		int64_t step = (delta + (delta >= 0 ? 2 : -2)) / 4;

		ts->offset_to_parent = (int32_t)(ts->offset_to_parent + step);
	}

	ts->delay_to_parent = sample->delay_us;
	if (sample->delay_us < ts->best_delay) {
		ts->best_delay = sample->delay_us;
	}

	/* Chain toward the root: (root - child) = (parent - child) + (root - parent).
	 * Summed mod 2^32 like every clock in this domain (the parent's half is wire
	 * input, so a signed add could overflow). */
	ts->root_offset = (int32_t)((uint32_t)ts->offset_to_parent +
				    (uint32_t)parent_root_offset);
	return true;
}

uint32_t remappr_timesync_to_root(const struct remappr_timesync *ts,
				  uint32_t local_ts)
{
	if (ts == NULL) {
		return local_ts;
	}
	return (uint32_t)(local_ts + (uint32_t)ts->root_offset);
}
