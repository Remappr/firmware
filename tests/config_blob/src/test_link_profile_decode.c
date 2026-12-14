/*
 * Link/latency profile (§8, N6) — resolver + constraint table + TBL_LINK_PROFILE
 * decoder tests on native_sim. Proves the default-equivalence invariant (an
 * absent table resolves to today's exact knobs), that the firmware constraint
 * table rejects out-of-range / dependency-violating overrides, and that the
 * decoder maps a built blob to the effective knobs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/link_profile.h>

#include "blob_builder.h"

/* ---- pure resolver + constraint table ------------------------------------ */

ZTEST(link_profile, test_default_is_balanced)
{
	struct remappr_link_profile p;

	remappr_link_profile_default(&p);

	zassert_equal(p.profile_id, REMAPPR_LINK_PROFILE_BALANCED);
	/* Default-equivalence: the balanced knobs are today's compile-time values. */
	zassert_equal(p.usart_baud, REMAPPR_LINK_PROFILE_DEF_BAUD);
	zassert_equal(p.t_elect_ms, REMAPPR_LINK_PROFILE_DEF_T_ELECT_MS);
	zassert_equal(p.elect_heartbeat_ms, REMAPPR_LINK_PROFILE_DEF_HEARTBEAT_MS);
	zassert_equal(p.elect_miss_limit, REMAPPR_LINK_PROFILE_DEF_MISS_LIMIT);
	zassert_equal(p.candidacy_stable_ms,
		      REMAPPR_LINK_PROFILE_DEF_CANDIDACY_STABLE_MS);
	zassert_equal(p.demotion_delay_ms,
		      REMAPPR_LINK_PROFILE_DEF_DEMOTION_DELAY_MS);
	zassert_equal(p.handover_min_interval_ms,
		      REMAPPR_LINK_PROFILE_DEF_HANDOVER_MIN_MS);
	zassert_equal(p.power_tier, REMAPPR_POWER_TIER_ANY);

	/* The default must itself satisfy the constraint table. */
	zassert_equal(remappr_link_profile_validate(&p, NULL),
		      REMAPPR_LINK_PROFILE_OK);
}

ZTEST(link_profile, test_all_base_profiles_valid)
{
	for (uint8_t id = 0; id < REMAPPR_LINK_PROFILE_COUNT; id++) {
		struct remappr_link_profile p;
		uint8_t bad = 0;

		zassert_equal(remappr_link_profile_resolve(id, NULL, 0, &p, &bad),
			      REMAPPR_LINK_PROFILE_OK, "profile %u invalid", id);
		zassert_equal(p.profile_id, id);
	}
}

ZTEST(link_profile, test_gaming_is_wired_only)
{
	struct remappr_link_profile p;

	zassert_equal(remappr_link_profile_resolve(REMAPPR_LINK_PROFILE_GAMING,
						   NULL, 0, &p, NULL),
		      REMAPPR_LINK_PROFILE_OK);
	zassert_equal(p.power_tier, REMAPPR_POWER_TIER_WIRED,
		      "gaming must require a wired power tier (§8.1)");
}

ZTEST(link_profile, test_unknown_profile_rejected)
{
	struct remappr_link_profile p;
	uint8_t bad = 0;

	zassert_equal(remappr_link_profile_resolve(99, NULL, 0, &p, &bad),
		      REMAPPR_LINK_PROFILE_ERR_PROFILE);
	zassert_equal(bad, 0xFF);
}

ZTEST(link_profile, test_override_applies)
{
	struct remappr_link_profile_override ovr = {
		.knob = REMAPPR_LPK_ELECT_HEARTBEAT_MS, .value = 200,
	};
	struct remappr_link_profile p;

	zassert_equal(remappr_link_profile_resolve(REMAPPR_LINK_PROFILE_BALANCED,
						   &ovr, 1, &p, NULL),
		      REMAPPR_LINK_PROFILE_OK);
	zassert_equal(p.elect_heartbeat_ms, 200);
	/* Unrelated knobs keep the base profile value. */
	zassert_equal(p.t_elect_ms, REMAPPR_LINK_PROFILE_DEF_T_ELECT_MS);
}

ZTEST(link_profile, test_override_out_of_range_rejected)
{
	struct remappr_link_profile_override ovr = {
		.knob = REMAPPR_LPK_ELECT_HEARTBEAT_MS, .value = 5, /* < 40 ms floor */
	};
	struct remappr_link_profile p;
	uint8_t bad = 0;

	zassert_equal(remappr_link_profile_resolve(REMAPPR_LINK_PROFILE_BALANCED,
						   &ovr, 1, &p, &bad),
		      REMAPPR_LINK_PROFILE_ERR_RANGE);
	zassert_equal(bad, REMAPPR_LPK_ELECT_HEARTBEAT_MS);
}

ZTEST(link_profile, test_override_unknown_knob_rejected)
{
	struct remappr_link_profile_override ovr = { .knob = 99, .value = 0 };
	struct remappr_link_profile p;

	zassert_equal(remappr_link_profile_resolve(REMAPPR_LINK_PROFILE_BALANCED,
						   &ovr, 1, &p, NULL),
		      REMAPPR_LINK_PROFILE_ERR_KNOB);
}

ZTEST(link_profile, test_cross_knob_dependency_rejected)
{
	/* candidacy 50 is in range (>= 40) but below the heartbeat 100: a node
	 * must survive at least one beat before it may campaign. */
	struct remappr_link_profile_override ovr = {
		.knob = REMAPPR_LPK_CANDIDACY_STABLE_MS, .value = 50,
	};
	struct remappr_link_profile p;
	uint8_t bad = 0;

	zassert_equal(remappr_link_profile_resolve(REMAPPR_LINK_PROFILE_BALANCED,
						   &ovr, 1, &p, &bad),
		      REMAPPR_LINK_PROFILE_ERR_DEPEND);
	zassert_equal(bad, REMAPPR_LPK_CANDIDACY_STABLE_MS);
}

ZTEST(link_profile, test_limit_accessor)
{
	struct remappr_link_profile_limit lim;

	zassert_equal(remappr_link_profile_limit(REMAPPR_LPK_ELECT_HEARTBEAT_MS,
						 &lim),
		      REMAPPR_LINK_PROFILE_OK);
	zassert_equal(lim.min, 40);
	zassert_equal(lim.max, 1000);
	zassert_equal(remappr_link_profile_limit(99, &lim),
		      REMAPPR_LINK_PROFILE_ERR_KNOB);
}

/* ---- TBL_LINK_PROFILE decoder -------------------------------------------- */

ZTEST(link_profile, test_decode_absent_is_default)
{
	struct bb b;
	struct remappr_link_profile out;
	bool present = true;

	bb_init(&b);
	bb_layer(&b, 1, 10, 200, 5); /* a non-LINK_PROFILE table */
	bb_finalize(&b, 1, 1, 1);

	zassert_equal(remappr_config_decode_link_profile(b.buf, b.len, &out,
							 &present),
		      REMAPPR_CONFIG_OK);
	zassert_false(present, "no table carried");
	zassert_equal(out.profile_id, REMAPPR_LINK_PROFILE_BALANCED);
	zassert_equal(out.elect_heartbeat_ms, REMAPPR_LINK_PROFILE_DEF_HEARTBEAT_MS);
}

ZTEST(link_profile, test_decode_gaming_profile)
{
	struct bb b;
	struct remappr_link_profile out;
	bool present = false;

	bb_init(&b);
	bb_link_profile(&b, REMAPPR_LINK_PROFILE_GAMING, NULL, 0);
	bb_finalize(&b, 1, 1, 1);

	zassert_equal(remappr_config_decode_link_profile(b.buf, b.len, &out,
							 &present),
		      REMAPPR_CONFIG_OK);
	zassert_true(present);
	zassert_equal(out.profile_id, REMAPPR_LINK_PROFILE_GAMING);
	zassert_equal(out.power_tier, REMAPPR_POWER_TIER_WIRED);
}

ZTEST(link_profile, test_decode_with_override)
{
	struct remappr_link_profile_override ovr = {
		.knob = REMAPPR_LPK_ELECT_HEARTBEAT_MS, .value = 250,
	};
	struct bb b;
	struct remappr_link_profile out;
	bool present = false;

	bb_init(&b);
	bb_link_profile(&b, REMAPPR_LINK_PROFILE_BALANCED, &ovr, 1);
	bb_finalize(&b, 1, 1, 1);

	zassert_equal(remappr_config_decode_link_profile(b.buf, b.len, &out,
							 &present),
		      REMAPPR_CONFIG_OK);
	zassert_true(present);
	zassert_equal(out.elect_heartbeat_ms, 250);
}

ZTEST(link_profile, test_decode_invalid_override_rejected)
{
	struct remappr_link_profile_override ovr = {
		.knob = REMAPPR_LPK_ELECT_HEARTBEAT_MS, .value = 5, /* below floor */
	};
	struct bb b;
	struct remappr_link_profile out;
	bool present = true;

	bb_init(&b);
	bb_link_profile(&b, REMAPPR_LINK_PROFILE_BALANCED, &ovr, 1);
	bb_finalize(&b, 1, 1, 1);

	/* The constraint table rejects the combo; the decoder resets to defaults. */
	zassert_equal(remappr_config_decode_link_profile(b.buf, b.len, &out,
							 &present),
		      REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_false(present);
	zassert_equal(out.elect_heartbeat_ms, REMAPPR_LINK_PROFILE_DEF_HEARTBEAT_MS);
}

ZTEST(link_profile, test_decode_unknown_profile_rejected)
{
	struct bb b;
	struct remappr_link_profile out;
	bool present = true;

	bb_init(&b);
	bb_link_profile(&b, 99, NULL, 0);
	bb_finalize(&b, 1, 1, 1);

	zassert_equal(remappr_config_decode_link_profile(b.buf, b.len, &out,
							 &present),
		      REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_false(present);
}

/* §8.1 (N6): a WIRED-tier profile (gaming) is permitted only on external power;
 * ANY-tier carries no constraint; NULL is refused. */
ZTEST(link_profile, test_power_tier_enforcement)
{
	struct remappr_link_profile prof;

	remappr_link_profile_default(&prof);
	zassert_equal(prof.power_tier, REMAPPR_POWER_TIER_ANY,
		      "the balanced default is ANY tier");
	zassert_true(remappr_link_profile_power_ok(&prof, false),
		     "ANY tier permitted on battery");
	zassert_true(remappr_link_profile_power_ok(&prof, true),
		     "ANY tier permitted on wired");

	prof.power_tier = REMAPPR_POWER_TIER_WIRED;
	zassert_false(remappr_link_profile_power_ok(&prof, false),
		      "WIRED tier rejected on battery");
	zassert_true(remappr_link_profile_power_ok(&prof, true),
		     "WIRED tier permitted when charging/wired");

	zassert_false(remappr_link_profile_power_ok(NULL, true), "NULL rejected");
}

/* Link speed plan S6: every base profile is BLE battery mode; fast is an
 * override that stays usable on battery (balanced is ANY tier); 2 is refused. */
ZTEST(link_profile, test_ble_host_mode_override)
{
	struct remappr_link_profile_override ovr = {
		.knob = REMAPPR_LPK_BLE_HOST_MODE, .value = REMAPPR_BLE_HOST_MODE_FAST,
	};
	struct remappr_link_profile p;
	struct bb b;
	bool present = false;

	for (uint8_t id = 0; id < REMAPPR_LINK_PROFILE_COUNT; id++) {
		zassert_equal(remappr_link_profile_resolve(id, NULL, 0, &p, NULL),
			      REMAPPR_LINK_PROFILE_OK);
		zassert_equal(p.ble_host_mode, REMAPPR_BLE_HOST_MODE_BATTERY,
			      "profile %u defaults to battery", id);
	}

	bb_init(&b);
	bb_link_profile(&b, REMAPPR_LINK_PROFILE_BALANCED, &ovr, 1);
	bb_finalize(&b, 1, 1, 1);
	zassert_equal(remappr_config_decode_link_profile(b.buf, b.len, &p, &present),
		      REMAPPR_CONFIG_OK);
	zassert_true(present);
	zassert_equal(p.ble_host_mode, REMAPPR_BLE_HOST_MODE_FAST);
	zassert_true(remappr_link_profile_power_ok(&p, false), "fast allowed on battery");

	ovr.value = 2;
	zassert_equal(remappr_link_profile_resolve(REMAPPR_LINK_PROFILE_BALANCED, &ovr, 1,
						   &p, NULL),
		      REMAPPR_LINK_PROFILE_ERR_RANGE);
}

ZTEST_SUITE(link_profile, NULL, NULL, NULL, NULL, NULL);
