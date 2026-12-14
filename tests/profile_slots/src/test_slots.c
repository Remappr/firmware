/*
 * profile_slots manager — BLE multi-host profile slots (§13, M6): select/clear/
 * status, the active-slot teardown/bring-up actions, and the connected/
 * disconnected/bonded host events. Pure logic, native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/profile_slots.h>

#define ADV_DIRECTED REMAPPR_PSLOT_ACT_ADV_DIRECTED
#define ADV_PAIRABLE REMAPPR_PSLOT_ACT_ADV_PAIRABLE
#define STOP_ADV     REMAPPR_PSLOT_ACT_STOP_ADV
#define DISCONNECT   REMAPPR_PSLOT_ACT_DISCONNECT
#define UNBOND       REMAPPR_PSLOT_ACT_UNBOND

ZTEST(profile_slots, test_init_clamps_and_defaults)
{
	struct remappr_profile_mgr m;

	zassert_equal(remappr_profile_init(&m, 5), 5);
	zassert_equal(remappr_profile_active(&m), 0, "slot 0 active at init");
	for (uint8_t i = 0; i < 5; i++) {
		const struct remappr_pslot *s = remappr_profile_slot(&m, i);

		zassert_not_null(s);
		zassert_false(s->bonded);
		zassert_false(s->connected);
	}

	/* Out-of-range slot query. */
	zassert_is_null(remappr_profile_slot(&m, 5));

	/* Count is clamped to [1, REMAPPR_PSLOT_MAX]. */
	zassert_equal(remappr_profile_init(&m, 0), 1);
	zassert_equal(remappr_profile_init(&m, 255), REMAPPR_PSLOT_MAX);
}

ZTEST(profile_slots, test_start_advertises_active)
{
	struct remappr_profile_mgr m;

	remappr_profile_init(&m, 3);

	/* Empty active slot → open pairing. */
	zassert_equal(remappr_profile_start(&m), ADV_PAIRABLE);

	/* Once bonded → directed (reconnect) advertising. */
	remappr_profile_on_bonded(&m, 0);
	zassert_equal(remappr_profile_start(&m), ADV_DIRECTED);
}

ZTEST(profile_slots, test_select_empty_then_bonded)
{
	struct remappr_profile_mgr m;

	remappr_profile_init(&m, 3);

	/* Selecting the already-active slot is a no-op. */
	zassert_equal(remappr_profile_select(&m, 0), REMAPPR_PSLOT_ACT_NONE);

	/* Switch to an empty, never-connected slot: stop adv + open pairing. */
	zassert_equal(remappr_profile_select(&m, 1), STOP_ADV | ADV_PAIRABLE);
	zassert_equal(remappr_profile_active(&m), 1);

	/* Bond + connect slot 1, switch away, then back: directed reconnect. */
	remappr_profile_on_bonded(&m, 1);
	zassert_equal(remappr_profile_select(&m, 2), STOP_ADV | ADV_PAIRABLE);
	zassert_equal(remappr_profile_select(&m, 1), STOP_ADV | ADV_DIRECTED);
}

ZTEST(profile_slots, test_select_disconnects_active_link)
{
	struct remappr_profile_mgr m;

	remappr_profile_init(&m, 3);
	remappr_profile_on_bonded(&m, 0);
	remappr_profile_on_connected(&m, 0);

	/* Leaving a connected slot must drop its link too. */
	uint32_t act = remappr_profile_select(&m, 1);

	zassert_equal(act, STOP_ADV | DISCONNECT | ADV_PAIRABLE);
	/* The old slot keeps its bond but is no longer the radio owner; the
	 * DISCONNECT is reported via on_disconnected by the glue later. */
	zassert_true(remappr_profile_slot(&m, 0)->connected,
		     "manager leaves the flag until on_disconnected confirms");
}

ZTEST(profile_slots, test_next_prev_wrap)
{
	struct remappr_profile_mgr m;

	remappr_profile_init(&m, 3);

	zassert_equal(remappr_profile_next(&m), STOP_ADV | ADV_PAIRABLE);
	zassert_equal(remappr_profile_active(&m), 1);
	remappr_profile_next(&m);
	zassert_equal(remappr_profile_active(&m), 2);
	remappr_profile_next(&m); /* wraps 2 -> 0 */
	zassert_equal(remappr_profile_active(&m), 0);
	remappr_profile_prev(&m); /* wraps 0 -> 2 */
	zassert_equal(remappr_profile_active(&m), 2);
}

ZTEST(profile_slots, test_clear_active_reopens_pairing)
{
	struct remappr_profile_mgr m;

	remappr_profile_init(&m, 3);
	remappr_profile_on_bonded(&m, 0);
	remappr_profile_on_connected(&m, 0);

	/* Clearing the connected active slot: unbond + drop + reopen pairing. */
	uint32_t act = remappr_profile_clear(&m, 0);

	zassert_equal(act, UNBOND | DISCONNECT | ADV_PAIRABLE);
	zassert_false(remappr_profile_slot(&m, 0)->bonded);
	zassert_false(remappr_profile_slot(&m, 0)->connected);
	zassert_equal(remappr_profile_active(&m), 0, "active slot is unchanged");
}

ZTEST(profile_slots, test_clear_inactive_slot)
{
	struct remappr_profile_mgr m;

	remappr_profile_init(&m, 3);
	remappr_profile_on_bonded(&m, 2);

	/* Clearing a non-active slot only unbonds it — the radio is untouched. */
	uint32_t act = remappr_profile_clear(&m, 2);

	zassert_equal(act, UNBOND);
	zassert_false(remappr_profile_slot(&m, 2)->bonded);
	zassert_equal(remappr_profile_active(&m), 0);

	/* Out of range → nothing. */
	zassert_equal(remappr_profile_clear(&m, 9), REMAPPR_PSLOT_ACT_NONE);
}

ZTEST(profile_slots, test_disconnect_reconnect_cycle)
{
	struct remappr_profile_mgr m;

	remappr_profile_init(&m, 3);
	remappr_profile_on_bonded(&m, 0);
	remappr_profile_on_connected(&m, 0);

	/* Active slot drops: re-advertise directed to the bonded peer. */
	zassert_equal(remappr_profile_on_disconnected(&m, 0), ADV_DIRECTED);
	zassert_false(remappr_profile_slot(&m, 0)->connected);

	/* A disconnect on a non-active slot is silent (it owns no radio). */
	remappr_profile_select(&m, 1);
	remappr_profile_on_bonded(&m, 0); /* still bonded */
	zassert_equal(remappr_profile_on_disconnected(&m, 0),
		      REMAPPR_PSLOT_ACT_NONE);
}

ZTEST(profile_slots, test_null_safety)
{
	zassert_equal(remappr_profile_init(NULL, 3), 0);
	zassert_equal(remappr_profile_active(NULL), REMAPPR_PSLOT_NONE);
	zassert_is_null(remappr_profile_slot(NULL, 0));
	zassert_equal(remappr_profile_start(NULL), REMAPPR_PSLOT_ACT_NONE);
	zassert_equal(remappr_profile_select(NULL, 0), REMAPPR_PSLOT_ACT_NONE);
	zassert_equal(remappr_profile_clear(NULL, 0), REMAPPR_PSLOT_ACT_NONE);
	zassert_equal(remappr_profile_on_connected(NULL, 0), REMAPPR_PSLOT_ACT_NONE);
	zassert_equal(remappr_profile_on_disconnected(NULL, 0),
		      REMAPPR_PSLOT_ACT_NONE);
	zassert_equal(remappr_profile_on_bonded(NULL, 0), REMAPPR_PSLOT_ACT_NONE);
}

ZTEST_SUITE(profile_slots, NULL, NULL, NULL, NULL, NULL);
