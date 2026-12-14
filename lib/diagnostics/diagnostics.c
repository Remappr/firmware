/*
 * Remappr diagnostics surface — pure encoder/decoder (see
 * lib/diagnostics/include/remappr/diagnostics.h). Pure C, fully bounds-checked, so the wire
 * codec is unit-tested on native_sim. No Zephyr dependency.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/diagnostics.h>
#include <remappr/byte_order.h>

#include <string.h>

static uint8_t pack_flags(const struct remappr_diagnostics *d)
{
	uint8_t f = 0;

	if (d->safe_mode)         { f |= REMAPPR_DIAG_FLAG_SAFE_MODE; }
	if (d->config_present)    { f |= REMAPPR_DIAG_FLAG_CONFIG_PRESENT; }
	if (d->config_valid)      { f |= REMAPPR_DIAG_FLAG_CONFIG_VALID; }
	if (d->role_fallback)     { f |= REMAPPR_DIAG_FLAG_ROLE_FALLBACK; }
	if (d->budget_ok)         { f |= REMAPPR_DIAG_FLAG_BUDGET_OK; }
	if (d->budget_valid)      { f |= REMAPPR_DIAG_FLAG_BUDGET_VALID; }
	if (d->reset_cause_valid) { f |= REMAPPR_DIAG_FLAG_RESET_CAUSE_VALID; }
	if (d->stack_valid)       { f |= REMAPPR_DIAG_FLAG_STACK_VALID; }
	return f;
}

int remappr_diagnostics_encode(const struct remappr_diagnostics *d,
			       uint8_t *buf, size_t cap, size_t *out_len)
{
	if (out_len != NULL) {
		*out_len = 0;
	}
	if (d == NULL || buf == NULL || cap < REMAPPR_DIAG_WIRE_LEN) {
		return REMAPPR_DIAG_ERR_BOUNDS;
	}

	buf[0] = REMAPPR_DIAG_FRAME_VERSION;
	buf[1] = d->role;
	buf[2] = d->personality;
	buf[3] = pack_flags(d);
	wr_u16(&buf[4], d->boot_attempts);
	wr_u32(&buf[6], d->reset_cause);
	wr_u32(&buf[10], d->config_version);
	buf[14] = d->module_count;
	wr_u32(&buf[15], d->enabled_modules);
	wr_u16(&buf[19], d->stack_min_free);

	for (size_t i = 0; i < REMAPPR_DIAG_POOL_COUNT; i++) {
		uint8_t *p = &buf[21 + i * 4];

		wr_u16(&p[0], d->pools[i].used);
		wr_u16(&p[2], d->pools[i].capacity);
	}

	/* v2 extension. Each field carries its raw value plus a validity bit in
	 * ext_flags, so the frame round-trips exactly (a zeroed snapshot encodes and
	 * decodes back to all-zero / all-invalid). */
	uint8_t ext = 0;

	if (d->link_valid)    { ext |= REMAPPR_DIAG_EXT_LINK_VALID; }
	if (d->battery_valid) { ext |= REMAPPR_DIAG_EXT_BATTERY_VALID; }
	if (d->uptime_valid)  { ext |= REMAPPR_DIAG_EXT_UPTIME_VALID; }
	buf[49] = ext;
	buf[50] = d->link_state;
	buf[51] = d->battery_soc;
	wr_u32(&buf[52], d->uptime_s);

	if (out_len != NULL) {
		*out_len = REMAPPR_DIAG_WIRE_LEN;
	}
	return REMAPPR_DIAG_OK;
}

int remappr_diagnostics_decode(const uint8_t *buf, size_t len,
			       struct remappr_diagnostics *out)
{
	if (out != NULL) {
		memset(out, 0, sizeof(*out));
	}
	if (out == NULL) {
		return REMAPPR_DIAG_ERR_TRUNCATED;
	}
	/* Need at least the version byte to decide how to parse the rest. */
	if (buf == NULL || len < 1) {
		return REMAPPR_DIAG_ERR_TRUNCATED;
	}
	/* Accept the current frame version and the legacy v1 (additive growth): a v1
	 * frame carries only the 49-byte prefix; the v2 fields stay zero/invalid.
	 * A version this decoder does not know (0, or a future >2) is rejected. */
	uint8_t version = buf[0];

	if (version != 1U && version != REMAPPR_DIAG_FRAME_VERSION) {
		return REMAPPR_DIAG_ERR_VERSION;
	}
	size_t need = (version == 1U) ? REMAPPR_DIAG_WIRE_LEN_V1
				      : REMAPPR_DIAG_WIRE_LEN;

	if (len < need) {
		return REMAPPR_DIAG_ERR_TRUNCATED;
	}

	uint8_t flags = buf[3];

	out->role              = buf[1];
	out->personality       = buf[2];
	out->safe_mode         = (flags & REMAPPR_DIAG_FLAG_SAFE_MODE) != 0;
	out->config_present    = (flags & REMAPPR_DIAG_FLAG_CONFIG_PRESENT) != 0;
	out->config_valid      = (flags & REMAPPR_DIAG_FLAG_CONFIG_VALID) != 0;
	out->role_fallback     = (flags & REMAPPR_DIAG_FLAG_ROLE_FALLBACK) != 0;
	out->budget_ok         = (flags & REMAPPR_DIAG_FLAG_BUDGET_OK) != 0;
	out->budget_valid      = (flags & REMAPPR_DIAG_FLAG_BUDGET_VALID) != 0;
	out->reset_cause_valid = (flags & REMAPPR_DIAG_FLAG_RESET_CAUSE_VALID) != 0;
	out->stack_valid       = (flags & REMAPPR_DIAG_FLAG_STACK_VALID) != 0;
	out->boot_attempts     = rd_u16(&buf[4]);
	out->reset_cause       = rd_u32(&buf[6]);
	out->config_version    = rd_u32(&buf[10]);
	out->module_count      = buf[14];
	out->enabled_modules   = rd_u32(&buf[15]);
	out->stack_min_free    = rd_u16(&buf[19]);

	for (size_t i = 0; i < REMAPPR_DIAG_POOL_COUNT; i++) {
		const uint8_t *p = &buf[21 + i * 4];

		out->pools[i].used     = rd_u16(&p[0]);
		out->pools[i].capacity = rd_u16(&p[2]);
	}

	if (version >= 2U) {
		uint8_t ext = buf[49];

		out->link_valid    = (ext & REMAPPR_DIAG_EXT_LINK_VALID) != 0;
		out->battery_valid = (ext & REMAPPR_DIAG_EXT_BATTERY_VALID) != 0;
		out->uptime_valid  = (ext & REMAPPR_DIAG_EXT_UPTIME_VALID) != 0;
		out->link_state    = buf[50];
		out->battery_soc   = buf[51];
		out->uptime_s      = rd_u32(&buf[52]);
	} else {
		/* v1 frame: no battery reading — leave the "unknown" sentinel so a
		 * caller that ignores battery_valid still reads a sane value. */
		out->battery_soc = 0xFFU;
	}

	return REMAPPR_DIAG_OK;
}
