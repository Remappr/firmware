/*
 * Remappr link/latency profile resolver + constraint table (plan §8, N6).
 *
 * Pure C: the three base profiles are constant knob tables, the constraint
 * table is per-knob min/max plus two cross-knob dependency rules, and the
 * balanced profile equals today's tuned build (default-equivalence). No Zephyr;
 * a consumer maps the resolved knobs onto its subsystem.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/link_profile.h>

/* Base profiles. Balanced uses the DEF_* macros so a Kconfig-aware consumer can
 * BUILD_ASSERT them against its own defaults (default-equivalence). */
static const struct remappr_link_profile profiles[REMAPPR_LINK_PROFILE_COUNT] = {
	[REMAPPR_LINK_PROFILE_BALANCED] = {
		.profile_id = REMAPPR_LINK_PROFILE_BALANCED,
		.usart_baud = REMAPPR_LINK_PROFILE_DEF_BAUD,
		.t_elect_ms = REMAPPR_LINK_PROFILE_DEF_T_ELECT_MS,
		.elect_heartbeat_ms = REMAPPR_LINK_PROFILE_DEF_HEARTBEAT_MS,
		.elect_miss_limit = REMAPPR_LINK_PROFILE_DEF_MISS_LIMIT,
		.candidacy_stable_ms = REMAPPR_LINK_PROFILE_DEF_CANDIDACY_STABLE_MS,
		.demotion_delay_ms = REMAPPR_LINK_PROFILE_DEF_DEMOTION_DELAY_MS,
		.handover_min_interval_ms = REMAPPR_LINK_PROFILE_DEF_HANDOVER_MIN_MS,
		.power_tier = REMAPPR_POWER_TIER_ANY,
	},
	[REMAPPR_LINK_PROFILE_GAMING] = {
		.profile_id = REMAPPR_LINK_PROFILE_GAMING,
		.usart_baud = 2000000U,
		.t_elect_ms = 50U,
		.elect_heartbeat_ms = 50U,
		.elect_miss_limit = 3U,
		.candidacy_stable_ms = 300U,
		.demotion_delay_ms = 800U,
		.handover_min_interval_ms = 2000U,
		.power_tier = REMAPPR_POWER_TIER_WIRED,
	},
	[REMAPPR_LINK_PROFILE_POWER_SAVE] = {
		.profile_id = REMAPPR_LINK_PROFILE_POWER_SAVE,
		.usart_baud = 1000000U,
		.t_elect_ms = 150U,
		.elect_heartbeat_ms = 250U,
		.elect_miss_limit = 4U,
		.candidacy_stable_ms = 800U,
		.demotion_delay_ms = 1500U,
		.handover_min_interval_ms = 4000U,
		.power_tier = REMAPPR_POWER_TIER_ANY,
	},
};

/* Firmware-owned constraint table: inclusive [min,max] per knob. The election
 * cadence floors are the real ones the plan names — heartbeat >= 40 ms keeps the
 * beacon under the 25 Hz PHY cap; baud is bounded by what the USART/HELLO
 * max_baud can carry. */
static const struct remappr_link_profile_limit knob_limits[REMAPPR_LPK_COUNT] = {
	[REMAPPR_LPK_USART_BAUD]              = { 115200U, 2000000U },
	[REMAPPR_LPK_T_ELECT_MS]              = { 20U, 1000U },
	[REMAPPR_LPK_ELECT_HEARTBEAT_MS]      = { 40U, 1000U },
	[REMAPPR_LPK_ELECT_MISS_LIMIT]        = { 1U, 16U },
	[REMAPPR_LPK_CANDIDACY_STABLE_MS]     = { 40U, 5000U },
	[REMAPPR_LPK_DEMOTION_DELAY_MS]       = { 100U, 10000U },
	[REMAPPR_LPK_HANDOVER_MIN_INTERVAL_MS] = { 100U, 20000U },
	[REMAPPR_LPK_POWER_TIER]              = { 0U, 1U },
	[REMAPPR_LPK_BLE_HOST_MODE]           = { 0U, 1U },
};

/* Read one knob's effective value from a resolved profile (for the range scan).
 * Keeps validate() field-agnostic without a second copy of the field list. */
static uint32_t knob_value(const struct remappr_link_profile *p, uint8_t knob)
{
	switch (knob) {
	case REMAPPR_LPK_USART_BAUD:             return p->usart_baud;
	case REMAPPR_LPK_T_ELECT_MS:             return p->t_elect_ms;
	case REMAPPR_LPK_ELECT_HEARTBEAT_MS:     return p->elect_heartbeat_ms;
	case REMAPPR_LPK_ELECT_MISS_LIMIT:       return p->elect_miss_limit;
	case REMAPPR_LPK_CANDIDACY_STABLE_MS:    return p->candidacy_stable_ms;
	case REMAPPR_LPK_DEMOTION_DELAY_MS:      return p->demotion_delay_ms;
	case REMAPPR_LPK_HANDOVER_MIN_INTERVAL_MS: return p->handover_min_interval_ms;
	case REMAPPR_LPK_POWER_TIER:             return p->power_tier;
	case REMAPPR_LPK_BLE_HOST_MODE:          return p->ble_host_mode;
	default:                                 return 0U;
	}
}

/* Apply one override, range-checking against knob_limits BEFORE the (narrowing)
 * store so a huge value cannot wrap into a valid field. */
static enum remappr_link_profile_status
apply_override(struct remappr_link_profile *p, uint8_t knob, uint32_t v)
{
	if (knob >= REMAPPR_LPK_COUNT) {
		return REMAPPR_LINK_PROFILE_ERR_KNOB;
	}
	if (v < knob_limits[knob].min || v > knob_limits[knob].max) {
		return REMAPPR_LINK_PROFILE_ERR_RANGE;
	}
	switch (knob) {
	case REMAPPR_LPK_USART_BAUD:             p->usart_baud = v; break;
	case REMAPPR_LPK_T_ELECT_MS:             p->t_elect_ms = (uint16_t)v; break;
	case REMAPPR_LPK_ELECT_HEARTBEAT_MS:     p->elect_heartbeat_ms = (uint16_t)v; break;
	case REMAPPR_LPK_ELECT_MISS_LIMIT:       p->elect_miss_limit = (uint8_t)v; break;
	case REMAPPR_LPK_CANDIDACY_STABLE_MS:    p->candidacy_stable_ms = (uint16_t)v; break;
	case REMAPPR_LPK_DEMOTION_DELAY_MS:      p->demotion_delay_ms = (uint16_t)v; break;
	case REMAPPR_LPK_HANDOVER_MIN_INTERVAL_MS: p->handover_min_interval_ms = (uint16_t)v; break;
	case REMAPPR_LPK_POWER_TIER:             p->power_tier = (uint8_t)v; break;
	case REMAPPR_LPK_BLE_HOST_MODE:          p->ble_host_mode = (uint8_t)v; break;
	default:                                 break;
	}
	return REMAPPR_LINK_PROFILE_OK;
}

enum remappr_link_profile_status
remappr_link_profile_validate(const struct remappr_link_profile *p,
			      uint8_t *bad_knob)
{
	/* Per-knob range. */
	for (uint8_t k = 0; k < REMAPPR_LPK_COUNT; k++) {
		uint32_t v = knob_value(p, k);

		if (v < knob_limits[k].min || v > knob_limits[k].max) {
			if (bad_knob != NULL) {
				*bad_knob = k;
			}
			return REMAPPR_LINK_PROFILE_ERR_RANGE;
		}
	}

	/* Cross-knob dependencies (plan §8): a node must survive at least one
	 * heartbeat before it may campaign, and must not re-hand-over faster than a
	 * demotion settles. */
	if (p->candidacy_stable_ms < p->elect_heartbeat_ms) {
		if (bad_knob != NULL) {
			*bad_knob = REMAPPR_LPK_CANDIDACY_STABLE_MS;
		}
		return REMAPPR_LINK_PROFILE_ERR_DEPEND;
	}
	if (p->handover_min_interval_ms < p->demotion_delay_ms) {
		if (bad_knob != NULL) {
			*bad_knob = REMAPPR_LPK_HANDOVER_MIN_INTERVAL_MS;
		}
		return REMAPPR_LINK_PROFILE_ERR_DEPEND;
	}
	return REMAPPR_LINK_PROFILE_OK;
}

enum remappr_link_profile_status
remappr_link_profile_resolve(uint8_t id,
			     const struct remappr_link_profile_override *ovr,
			     size_t n, struct remappr_link_profile *out,
			     uint8_t *bad_knob)
{
	if (id >= REMAPPR_LINK_PROFILE_COUNT) {
		if (bad_knob != NULL) {
			*bad_knob = 0xFFU;
		}
		return REMAPPR_LINK_PROFILE_ERR_PROFILE;
	}

	*out = profiles[id];

	for (size_t i = 0; i < n; i++) {
		enum remappr_link_profile_status s =
			apply_override(out, ovr[i].knob, ovr[i].value);

		if (s != REMAPPR_LINK_PROFILE_OK) {
			if (bad_knob != NULL) {
				*bad_knob = ovr[i].knob;
			}
			return s;
		}
	}
	return remappr_link_profile_validate(out, bad_knob);
}

void remappr_link_profile_default(struct remappr_link_profile *out)
{
	*out = profiles[REMAPPR_LINK_PROFILE_BALANCED];
}

enum remappr_link_profile_status
remappr_link_profile_limit(uint8_t knob, struct remappr_link_profile_limit *out)
{
	if (knob >= REMAPPR_LPK_COUNT) {
		return REMAPPR_LINK_PROFILE_ERR_KNOB;
	}
	*out = knob_limits[knob];
	return REMAPPR_LINK_PROFILE_OK;
}

bool remappr_link_profile_power_ok(const struct remappr_link_profile *p,
				   bool powered)
{
	if (p == NULL) {
		return false;
	}
	/* §8.1: a WIRED-tier profile (gaming) requires external/charging power; an
	 * ANY-tier profile carries no power constraint. */
	if (p->power_tier == REMAPPR_POWER_TIER_WIRED) {
		return powered;
	}
	return true;
}
