// Pattern check: no GoF pattern (-) — rejected — unit tests of a pure core; plain ztest cases, no abstraction.
/*
 * BLE peer link core (docs/plans/universal-device-model.md §8.5, D6 BLE part 2a):
 * the pairing window, the reconnect roles in turns, the link keeping its
 * roles, and the connection filters.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
#include <zephyr/ztest.h>

#include <remappr/peer_ble.h>

#define YIELD  3000U
#define T0     1000U

static struct remappr_pble p;

static struct remappr_pble_plan tick(uint32_t now)
{
	return remappr_pble_tick(&p, now);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	remappr_pble_init(&p, YIELD, T0);
}

ZTEST(peer_ble, test_unbonded_without_a_window_is_quiet)
{
	struct remappr_pble_plan pl = tick(T0 + 10U);

	zassert_equal(pl.adv, REMAPPR_PBLE_ADV_OFF);
	zassert_equal(pl.scan, REMAPPR_PBLE_SCAN_OFF);
	zassert_false(pl.drop_link);
	zassert_false(pl.store);
}

/* Ruling 3: the half with its own host link scans (central); the other only
 * advertises. */
ZTEST(peer_ble, test_window_host_half_scans_other_advertises)
{
	remappr_pble_set_host(&p, true);
	remappr_pble_pair(&p, 30U, T0);
	struct remappr_pble_plan pl = tick(T0 + 1U);

	zassert_equal(pl.adv, REMAPPR_PBLE_ADV_PAIRABLE);
	zassert_equal(pl.scan, REMAPPR_PBLE_SCAN_PAIRING);

	remappr_pble_set_host(&p, false);
	pl = tick(T0 + 2U);
	zassert_equal(pl.adv, REMAPPR_PBLE_ADV_PAIRABLE);
	zassert_equal(pl.scan, REMAPPR_PBLE_SCAN_OFF);
}

ZTEST(peer_ble, test_window_ends_after_its_seconds_or_at_zero)
{
	remappr_pble_pair(&p, 2U, T0);
	zassert_equal(tick(T0 + 1999U).adv, REMAPPR_PBLE_ADV_PAIRABLE);
	zassert_equal(tick(T0 + 2000U).adv, REMAPPR_PBLE_ADV_OFF, "closed at the end");
	zassert_false(p.pairing);

	remappr_pble_pair(&p, 30U, T0);
	remappr_pble_pair(&p, 0U, T0 + 5U);
	zassert_equal(tick(T0 + 6U).adv, REMAPPR_PBLE_ADV_OFF, "0 closes it");
}

/* A window that runs across the 32-bit millisecond wrap still ends on time. */
ZTEST(peer_ble, test_window_across_the_clock_wrap)
{
	const uint32_t near = UINT32_MAX - 500U;

	remappr_pble_pair(&p, 1U, near);
	zassert_equal(tick(near + 999U).adv, REMAPPR_PBLE_ADV_PAIRABLE);
	zassert_equal(tick(near + 1000U).adv, REMAPPR_PBLE_ADV_OFF);
}

/* The link's role is recorded once, and the link closes the window. */
ZTEST(peer_ble, test_link_up_records_its_role_once)
{
	remappr_pble_pair(&p, 30U, T0);
	remappr_pble_link_up(&p, REMAPPR_PBLE_CENTRAL);
	zassert_true(p.bonded);
	zassert_false(p.pairing, "the window found its peer");

	struct remappr_pble_plan pl = tick(T0 + 101U);

	zassert_true(pl.store);
	zassert_false(pl.drop_link);
	zassert_equal(pl.adv, REMAPPR_PBLE_ADV_OFF, "linked: no advert");
	zassert_equal(pl.scan, REMAPPR_PBLE_SCAN_OFF, "linked: no scan");
	zassert_equal(p.last_role, REMAPPR_PBLE_CENTRAL);
	zassert_false(tick(T0 + 102U).store, "stored once");
}

/* Amended ruling 2 (HIL F8): the link keeps the roles it formed with. A
 * peripheral link is recorded as such and never dropped for a role swap, so
 * the next reconnect runs it again. */
ZTEST(peer_ble, test_link_keeps_its_roles)
{
	remappr_pble_link_up(&p, REMAPPR_PBLE_PERIPHERAL);
	zassert_true(tick(T0 + 1U).store);
	zassert_equal(p.last_role, REMAPPR_PBLE_PERIPHERAL);
	for (uint32_t t = T0 + 2U; t < T0 + 10U * YIELD; t += YIELD / 3U) {
		zassert_false(tick(t).drop_link, "no swap");
	}

	remappr_pble_link_down(&p, T0 + 20U * YIELD);
	struct remappr_pble_plan pl = tick(T0 + 20U * YIELD + 1U);

	zassert_equal(pl.adv, REMAPPR_PBLE_ADV_BONDED, "the peripheral advertises first");
	zassert_equal(pl.scan, REMAPPR_PBLE_SCAN_OFF);
}

/* Ruling 4 fallback: the last role all the time, the other one in turns. */
ZTEST(peer_ble, test_reconnect_adds_the_other_role_in_turns)
{
	remappr_pble_restore(&p, true, REMAPPR_PBLE_CENTRAL);
	remappr_pble_link_down(&p, T0);

	zassert_equal(tick(T0).scan, REMAPPR_PBLE_SCAN_RECONNECT);
	zassert_equal(tick(T0).adv, REMAPPR_PBLE_ADV_OFF);
	zassert_equal(tick(T0 + YIELD - 1U).scan, REMAPPR_PBLE_SCAN_RECONNECT);
	zassert_equal(tick(T0 + YIELD).adv, REMAPPR_PBLE_ADV_BONDED, "its turn to advertise");
	zassert_equal(tick(T0 + YIELD).scan, REMAPPR_PBLE_SCAN_RECONNECT, "keeps its role");
	zassert_equal(tick(T0 + 2U * YIELD).scan, REMAPPR_PBLE_SCAN_RECONNECT);
	zassert_equal(tick(T0 + 2U * YIELD).adv, REMAPPR_PBLE_ADV_OFF);
}

/* Halves that recorded opposite roles can meet at any moment, however far apart
 * they lost the link: one of them rebooting must not wait for the turns to line
 * up. */
ZTEST(peer_ble, test_opposite_records_always_meet)
{
	static struct remappr_pble q;

	remappr_pble_restore(&p, true, REMAPPR_PBLE_CENTRAL);
	remappr_pble_link_down(&p, T0);
	remappr_pble_init(&q, YIELD + YIELD / 3U, T0 + 5U * YIELD / 2U);
	remappr_pble_restore(&q, true, REMAPPR_PBLE_PERIPHERAL);

	for (uint32_t t = T0 + 5U * YIELD / 2U; t < T0 + 12U * YIELD; t += YIELD / 8U) {
		zassert_equal(tick(t).scan, REMAPPR_PBLE_SCAN_RECONNECT, "at %u", t);
		zassert_equal(remappr_pble_tick(&q, t).adv, REMAPPR_PBLE_ADV_BONDED, "at %u", t);
	}
}

/* No recorded role: the half with its own host link scans first. */
ZTEST(peer_ble, test_reconnect_without_a_record_follows_the_host_link)
{
	remappr_pble_restore(&p, true, 0xFFU);
	zassert_equal(p.last_role, REMAPPR_PBLE_NONE, "a bad record reads as none");

	remappr_pble_set_host(&p, true);
	zassert_equal(tick(T0).scan, REMAPPR_PBLE_SCAN_RECONNECT);
	remappr_pble_set_host(&p, false);
	zassert_equal(tick(T0).adv, REMAPPR_PBLE_ADV_BONDED);
}

/* Pairing again on a linked half drops the link so a new half can join. */
ZTEST(peer_ble, test_pairing_while_linked_drops_the_link)
{
	remappr_pble_link_up(&p, REMAPPR_PBLE_CENTRAL);
	(void)tick(T0 + 1U);

	remappr_pble_pair(&p, 30U, T0 + 10U);
	zassert_true(tick(T0 + 11U).drop_link);
	remappr_pble_link_down(&p, T0 + 20U);
	zassert_equal(tick(T0 + 21U).adv, REMAPPR_PBLE_ADV_PAIRABLE);
}

ZTEST(peer_ble, test_forgotten_peer_goes_quiet)
{
	remappr_pble_restore(&p, true, REMAPPR_PBLE_PERIPHERAL);
	zassert_equal(tick(T0).adv, REMAPPR_PBLE_ADV_BONDED);
	remappr_pble_unbonded(&p);
	zassert_equal(tick(T0).adv, REMAPPR_PBLE_ADV_OFF);
	zassert_equal(p.last_role, REMAPPR_PBLE_NONE);
}

/* Ruling 1, the peripheral's filter: anyone in the window, else the bond. */
ZTEST(peer_ble, test_accept_filter)
{
	zassert_false(remappr_pble_accept(&p, true, T0), "no bond, no window");
	remappr_pble_pair(&p, 30U, T0);
	zassert_true(remappr_pble_accept(&p, false, T0 + 1U), "a new half in the window");
	remappr_pble_pair(&p, 0U, T0 + 2U);
	remappr_pble_restore(&p, true, REMAPPR_PBLE_PERIPHERAL);
	zassert_true(remappr_pble_accept(&p, true, T0 + 3U), "the bonded coordinator");
	zassert_false(remappr_pble_accept(&p, false, T0 + 3U), "a stranger");
}

/* Ruling 1, the central's filter: the peer UUID with this cluster's id or none
 * in the window, else the bonded peer's address. */
ZTEST(peer_ble, test_scan_filter)
{
	struct remappr_pble_advert a = {.peer_uuid = true, .cluster_id = 0x1234U};

	remappr_pble_set_cluster_id(&p, 0x1234U);
	zassert_false(remappr_pble_scan_match(&p, &a, T0), "no bond, no window");

	remappr_pble_pair(&p, 30U, T0);
	zassert_true(remappr_pble_scan_match(&p, &a, T0 + 1U), "same cluster");
	a.cluster_id = 0U;
	zassert_true(remappr_pble_scan_match(&p, &a, T0 + 1U), "a fresh half");
	a.cluster_id = 0x9999U;
	zassert_false(remappr_pble_scan_match(&p, &a, T0 + 1U), "another cluster");
	remappr_pble_set_cluster_id(&p, 0U);
	zassert_true(remappr_pble_scan_match(&p, &a, T0 + 1U), "this half is fresh");
	a.peer_uuid = false;
	zassert_false(remappr_pble_scan_match(&p, &a, T0 + 1U), "not a peer advert");

	remappr_pble_pair(&p, 0U, T0 + 2U);
	remappr_pble_restore(&p, true, REMAPPR_PBLE_CENTRAL);
	a.peer_uuid = true;
	a.bonded_addr = false;
	zassert_false(remappr_pble_scan_match(&p, &a, T0 + 3U), "not the bonded peer");
	a.bonded_addr = true;
	zassert_true(remappr_pble_scan_match(&p, &a, T0 + 3U), "the bonded peer");
}

/* Ruling 3: of two links, the one whose central has the lower address stays.
 * The most significant byte is the last one. */
ZTEST(peer_ble, test_duplicate_link_keeps_the_lower_central)
{
	const uint8_t lo[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x10};
	const uint8_t hi[6] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x20};

	zassert_equal(remappr_pble_dup_keep(lo, hi), 0);
	zassert_equal(remappr_pble_dup_keep(hi, lo), 1);
	zassert_equal(remappr_pble_dup_keep(lo, lo), 0, "the same: keep the first");
}

/* The advert's service data: the peer UUID, then the cluster id. */
ZTEST(peer_ble, test_service_data_round_trip)
{
	static const uint8_t uuid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	uint8_t buf[REMAPPR_PBLE_SVC_DATA_LEN];
	uint64_t id = 0U;

	remappr_pble_svc_data(buf, uuid, 0x1122334455667788ULL);
	zassert_equal(buf[16], 0x88, "little-endian");
	zassert_true(remappr_pble_svc_data_parse(buf, sizeof(buf), uuid, &id));
	zassert_equal(id, 0x1122334455667788ULL);

	zassert_false(remappr_pble_svc_data_parse(buf, sizeof(buf) - 1U, uuid, &id), "short");
	buf[0] ^= 0xFFU;
	zassert_false(remappr_pble_svc_data_parse(buf, sizeof(buf), uuid, &id), "another UUID");
}

ZTEST_SUITE(peer_ble, NULL, NULL, before, NULL, NULL);
