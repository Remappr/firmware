/*
 * Remappr diagnostics surface — pure encoder/decoder (see
 * include/remappr/diagnostics.h). Pure C, fully bounds-checked, so the wire
 * codec is unit-tested on native_sim. No Zephyr dependency.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/diagnostics.h>

#include <string.h>

static void wr_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

static void wr_u32(uint8_t *p, uint32_t v)
{
	wr_u16(&p[0], (uint16_t)(v & 0xFFFF));
	wr_u16(&p[2], (uint16_t)(v >> 16));
}

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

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
	if (buf[0] != REMAPPR_DIAG_FRAME_VERSION) {
		return REMAPPR_DIAG_ERR_VERSION;
	}
	if (len < REMAPPR_DIAG_WIRE_LEN) {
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

	return REMAPPR_DIAG_OK;
}
