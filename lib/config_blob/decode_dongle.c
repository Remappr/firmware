/*
 * Remappr config blob — DONGLE table decoder: the settings a config sets on a
 * 2.4 GHz dongle (pairing window, failsafe, roster horizon, NKRO routing, USB
 * submit wait). Decodes the optional TBL_DONGLE (layout documented in
 * lib/config_blob/include/remappr/config_blob.h). Pure C, bounds-checked, unit-tested on
 * native_sim; the dongle app applies the result.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U

/* A set field must sit inside [min, max]; a clear one is not checked. */
static bool in_range(uint16_t set, uint16_t bit, uint32_t v, uint32_t min,
		     uint32_t max)
{
	return (set & bit) == 0U || (v >= min && v <= max);
}

static int check_ranges(const struct remappr_dongle_settings *d)
{
	const uint16_t set = d->set;

	if (!in_range(set, REMAPPR_DONGLE_SET_PAIR_WINDOW, d->pair_window_ms,
		      REMAPPR_DONGLE_PAIR_WINDOW_MIN_MS,
		      REMAPPR_DONGLE_PAIR_WINDOW_MAX_MS) ||
	    !in_range(set, REMAPPR_DONGLE_SET_PAIR_DONE_REPLAY,
		      d->pair_done_replay_ms, 0U,
		      REMAPPR_DONGLE_PAIR_DONE_REPLAY_MAX_MS) ||
	    !in_range(set, REMAPPR_DONGLE_SET_FAILSAFE, d->failsafe_ms,
		      REMAPPR_DONGLE_FAILSAFE_MIN_MS,
		      REMAPPR_DONGLE_FAILSAFE_MAX_MS) ||
	    !in_range(set, REMAPPR_DONGLE_SET_ROSTER_LIVE, d->roster_live_ms,
		      REMAPPR_DONGLE_ROSTER_LIVE_MIN_MS,
		      REMAPPR_DONGLE_ROSTER_LIVE_MAX_MS) ||
	    !in_range(set, REMAPPR_DONGLE_SET_HID_SUBMIT,
		      d->hid_submit_timeout_ms, 0U,
		      REMAPPR_DONGLE_HID_SUBMIT_MAX_MS)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	/* The roster ("online") horizon must not trip before the HID failsafe:
	 * a node would read offline while its keys are still considered held. */
	const uint16_t both = REMAPPR_DONGLE_SET_FAILSAFE |
			      REMAPPR_DONGLE_SET_ROSTER_LIVE;

	if ((set & both) == both && d->roster_live_ms < d->failsafe_ms) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_dongle(const uint8_t *buf, size_t len,
				 struct remappr_dongle_settings *out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out, 0, sizeof(*out));

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_DONGLE, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* optional: absent sets nothing */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_DONGLE_TBL_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	struct remappr_dongle_settings d = {
		.set = rd_u16(&data[0]),
		.nkro = (data[2] & REMAPPR_DONGLE_FLAG_NKRO) != 0U,
		.hid_submit_timeout_ms = data[3],
		.pair_window_ms = rd_u32(&data[4]),
		.pair_done_replay_ms = rd_u16(&data[8]),
		.failsafe_ms = rd_u16(&data[10]),
		.roster_live_ms = rd_u16(&data[12]),
	};
	int rc = check_ranges(&d);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	/* A field the config does not set reads as zero, whatever its bytes. */
	out->set = d.set;
	out->nkro = (d.set & REMAPPR_DONGLE_SET_NKRO) ? d.nkro : false;
	out->hid_submit_timeout_ms =
		(d.set & REMAPPR_DONGLE_SET_HID_SUBMIT) ? d.hid_submit_timeout_ms : 0U;
	out->pair_window_ms =
		(d.set & REMAPPR_DONGLE_SET_PAIR_WINDOW) ? d.pair_window_ms : 0U;
	out->pair_done_replay_ms = (d.set & REMAPPR_DONGLE_SET_PAIR_DONE_REPLAY)
					   ? d.pair_done_replay_ms
					   : 0U;
	out->failsafe_ms = (d.set & REMAPPR_DONGLE_SET_FAILSAFE) ? d.failsafe_ms : 0U;
	out->roster_live_ms =
		(d.set & REMAPPR_DONGLE_SET_ROSTER_LIVE) ? d.roster_live_ms : 0U;
	return REMAPPR_CONFIG_OK;
}
