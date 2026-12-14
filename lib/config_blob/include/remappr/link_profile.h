/*
 * Remappr link/latency profiles (universal node system plan §8, N6).
 *
 * A config-blob-selected profile (`gaming` / `balanced` / `power-save`) plus
 * optional per-knob override records resolve to one struct of effective link
 * knobs — node-bus USART baud, the §6 election cadence, and a power tier. This
 * header is the pure, firmware-OWNED model:
 *
 *   - remappr_link_profile_resolve(): base profile + overrides -> effective knobs
 *   - remappr_link_profile_validate(): a machine-checkable constraint table
 *     (per-knob min/max + cross-knob dependencies), enforced at COMMIT so the
 *     app can never push an invalid combo; also exportable to the app via the
 *     limits facade so it does not submit blind.
 *   - the DEFAULT (balanced) values ARE today's compile-time knobs, so a blob
 *     with no TBL_LINK_PROFILE resolves bit-identically to the current build
 *     (the plan's "default-equivalence invariant"). The REMAPPR_LINK_PROFILE_DEF_*
 *     macros below let a Kconfig-aware consumer BUILD_ASSERT that equivalence.
 *
 * Pure C (no Zephyr): defaults are literals here; a consumer maps the resolved
 * knobs onto its subsystem (node_bus seeds the election cadence from them; the
 * BLE glue takes the host link mode). The knob set is append-only — new knobs
 * get added here and default to today's values. The 2.4 GHz radio knobs
 * (keepalive, beacon loss, repeats, auto-pair) live in TBL_RADIO instead
 * (remappr/radio_settings.h): they are per-device settings, not presets.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_LINK_PROFILE_H_
#define REMAPPR_LINK_PROFILE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Balanced (= today's tuned build) knob values. Used both to build the balanced
 * profile below and to BUILD_ASSERT default-equivalence in a Kconfig-aware
 * consumer (e.g. node_bus asserts these equal its CONFIG_* election defaults). */
#define REMAPPR_LINK_PROFILE_DEF_BAUD                1000000U
#define REMAPPR_LINK_PROFILE_DEF_T_ELECT_MS          100U
#define REMAPPR_LINK_PROFILE_DEF_HEARTBEAT_MS        100U
#define REMAPPR_LINK_PROFILE_DEF_MISS_LIMIT          3U
#define REMAPPR_LINK_PROFILE_DEF_CANDIDACY_STABLE_MS 500U
#define REMAPPR_LINK_PROFILE_DEF_DEMOTION_DELAY_MS   1000U
#define REMAPPR_LINK_PROFILE_DEF_HANDOVER_MIN_MS     3000U

/** Selectable base profiles (the config-blob profile byte). */
enum remappr_link_profile_id {
	REMAPPR_LINK_PROFILE_BALANCED   = 0, /* today's tuned values (default) */
	REMAPPR_LINK_PROFILE_GAMING     = 1, /* low-latency, wired-only */
	REMAPPR_LINK_PROFILE_POWER_SAVE = 2, /* slow cadences, battery-friendly */
	REMAPPR_LINK_PROFILE_COUNT
};

/** Power tier a profile requires (§8.1). Enforced at COMMIT against P2 state. */
enum remappr_power_tier {
	REMAPPR_POWER_TIER_ANY   = 0, /* battery or wired */
	REMAPPR_POWER_TIER_WIRED = 1, /* charging / wired only (gaming) */
};

/** BLE host link mode (link speed plan S6). Every base profile is BATTERY;
 *  FAST is only ever an override, so it works on battery too. */
enum remappr_ble_host_mode {
	REMAPPR_BLE_HOST_MODE_BATTERY = 0, /* 7.5-15 ms, latency 30 (the build's PREF values) */
	REMAPPR_BLE_HOST_MODE_FAST    = 1, /* 7.5 ms, latency 0 (gaming) */
};

/** One overridable knob (an override record's target). Append-only. */
enum remappr_link_profile_knob {
	REMAPPR_LPK_USART_BAUD             = 0,
	REMAPPR_LPK_T_ELECT_MS             = 1,
	REMAPPR_LPK_ELECT_HEARTBEAT_MS     = 2,
	REMAPPR_LPK_ELECT_MISS_LIMIT       = 3,
	REMAPPR_LPK_CANDIDACY_STABLE_MS    = 4,
	REMAPPR_LPK_DEMOTION_DELAY_MS      = 5,
	REMAPPR_LPK_HANDOVER_MIN_INTERVAL_MS = 6,
	REMAPPR_LPK_POWER_TIER             = 7,
	REMAPPR_LPK_BLE_HOST_MODE          = 8,
	REMAPPR_LPK_COUNT
};

/** The resolved, effective link knobs a consumer applies. */
struct remappr_link_profile {
	uint8_t  profile_id;               /* enum remappr_link_profile_id */
	uint32_t usart_baud;               /* node-bus USART baud */
	uint16_t t_elect_ms;               /* §6 campaign window */
	uint16_t elect_heartbeat_ms;       /* §6 main beacon / heartbeat period */
	uint8_t  elect_miss_limit;         /* missed beacons before failover */
	uint16_t candidacy_stable_ms;      /* link-stable window before candidacy */
	uint16_t demotion_delay_ms;        /* voluntary demotion delay */
	uint16_t handover_min_interval_ms; /* min spacing between handovers */
	uint8_t  power_tier;               /* enum remappr_power_tier */
	uint8_t  ble_host_mode;            /* enum remappr_ble_host_mode */
};

/** One per-knob override record decoded from TBL_LINK_PROFILE. */
struct remappr_link_profile_override {
	uint8_t  knob;  /* enum remappr_link_profile_knob */
	uint32_t value; /* replaces the base profile's field (clamped by validate) */
};

/** Resolve/validate result. */
enum remappr_link_profile_status {
	REMAPPR_LINK_PROFILE_OK = 0,
	REMAPPR_LINK_PROFILE_ERR_PROFILE, /* unknown base profile id */
	REMAPPR_LINK_PROFILE_ERR_KNOB,    /* unknown knob in an override */
	REMAPPR_LINK_PROFILE_ERR_RANGE,   /* a knob is outside its min/max */
	REMAPPR_LINK_PROFILE_ERR_DEPEND,  /* a cross-knob dependency is violated */
};

/**
 * Fill @p out with base profile @p id, apply @p n overrides, then validate the
 * result against the constraint table.
 * @return OK, or the first violation; on a non-OK return @p out holds the
 * (possibly partial) resolution and *@p bad_knob (if non-NULL) is the offending
 * enum remappr_link_profile_knob (or 0xFF for an unknown profile id).
 */
enum remappr_link_profile_status
remappr_link_profile_resolve(uint8_t id,
			     const struct remappr_link_profile_override *ovr,
			     size_t n, struct remappr_link_profile *out,
			     uint8_t *bad_knob);

/**
 * Validate a fully-populated profile against the constraint table (per-knob
 * min/max + cross-knob dependencies). Used at COMMIT so an invalid combo is
 * rejected rather than shipped. @return OK or the first violation; *@p bad_knob
 * (if non-NULL) names the offending knob.
 */
enum remappr_link_profile_status
remappr_link_profile_validate(const struct remappr_link_profile *p,
			      uint8_t *bad_knob);

/**
 * The compiled-in default profile (balanced) — the exact knob values a blob
 * without TBL_LINK_PROFILE must resolve to (default-equivalence invariant).
 */
void remappr_link_profile_default(struct remappr_link_profile *out);

/** Inclusive [min,max] constraint for one knob, for the limits export/facade. */
struct remappr_link_profile_limit {
	uint32_t min;
	uint32_t max;
};

/**
 * Copy knob @p knob's inclusive range into @p out. @return OK or ERR_KNOB for an
 * unknown knob. Lets the app fetch the firmware-owned limits (GET_DEVICE_INFO)
 * so its profile UI cannot offer an out-of-range value.
 */
enum remappr_link_profile_status
remappr_link_profile_limit(uint8_t knob, struct remappr_link_profile_limit *out);

/**
 * True iff @p p's power tier permits activation given the live @p powered state
 * (charging / on external power). A WIRED-tier profile (gaming, §8.1) requires
 * external power; an ANY-tier profile is always permitted; @p p NULL -> false.
 * COMMIT-time enforcement against the P2 battery/charger state — callers should
 * fail OPEN (treat an unknown power source as powered) so a node with no
 * charging sensor is never blocked.
 */
bool remappr_link_profile_power_ok(const struct remappr_link_profile *p,
				   bool powered);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_LINK_PROFILE_H_ */
