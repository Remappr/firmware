/*
 * ESB peer link, D6 parts 2a, 2b and 3 (docs/universal-device-model.md §8.4): the
 * role glue hands the one radio between the device link and the coordinator's
 * mini-hub, the mini-hub beacons every period on its own thread, runs on the
 * shared bond's address, and pairing reaches whichever role the radio has.
 * Runs the real peer_esb.c / peer_hub.c / phy_role.c over the mock PHY; the
 * device link is a fake that records how it was parked and armed.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/ztest.h>
#include <errno.h>
#include <string.h>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/settings/settings.h>

#include <remappr/peer_bond.h>
#include <remappr/peer_esb.h>
#include <remappr/radio.h>
#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>

/* phy_mock.c's inspection hook (same layout). */
struct phy_mock_frame {
	uint8_t pipe;
	uint8_t len;
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};
const struct phy_mock_frame *phy_mock_get_last_downlink(void);
void phy_mock_get_hub_addr(uint8_t base[4], uint8_t prefixes[8]);

/* ---- the device link, faked ---- */
static int suspend_calls, resume_calls;
static int suspend_rc;

int remappr_radio_suspend(bool suspend)
{
	if (suspend) {
		suspend_calls++;
		return suspend_rc;
	}
	resume_calls++;
	return 0;
}

static int arm_calls, disarm_calls, unpair_calls;
static uint16_t short_id; /* != 0: the device link holds a bond */

int remappr_radio_pair(bool arm)
{
	if (arm) {
		arm_calls++;
	} else {
		disarm_calls++;
	}
	return 0;
}

int remappr_radio_unpair(void)
{
	unpair_calls++;
	return 0;
}

uint16_t remappr_radio_self_short_id(void)
{
	return short_id;
}

/* ---- the shared bond ---- */
static const struct remappr_peer_bond stored = {
	.version = REMAPPR_RADIO_PROTO_VERSION,
	.link = {.pipe = 1, .addr_base = {0xA1, 0xA2, 0xA3, 0xA4}, .addr_prefix = 0x41},
	.ltk = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16},
	.short_id = 1,
	.member_type = 1,
	.member_id = {6, 5, 4, 3, 2, 1},
};

static void bond_put(const struct remappr_peer_bond *b)
{
	uint8_t blob[REMAPPR_PEER_BOND_LEN];

	zassert_ok(settings_subsys_init());
	if (b == NULL) {
		(void)settings_delete(REMAPPR_PEER_BOND_KEY);
		return;
	}
	remappr_peer_bond_encode(b, blob);
	zassert_ok(settings_save_one(REMAPPR_PEER_BOND_KEY, blob, sizeof(blob)));
}

/* The latest beacon on air, or false if the last downlink is not one. */
static bool last_beacon(struct remappr_radio_beacon *b)
{
	const struct phy_mock_frame *f = phy_mock_get_last_downlink();

	return f->len != 0U && remappr_radio_beacon_decode(f->data, f->len, b) == 0;
}

/* Distinct beacons seen in @p ms, sampling every millisecond. */
static int beacons_in(int ms)
{
	struct remappr_radio_beacon b;
	uint32_t last = UINT32_MAX;
	int n = 0;

	for (int i = 0; i < ms; i++) {
		if (last_beacon(&b) && b.epoch_us != last) {
			last = b.epoch_us;
			n++;
		}
		k_msleep(1);
	}
	return n;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	suspend_rc = 0;
	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_DEV));
	suspend_calls = 0;
	resume_calls = 0;
	arm_calls = 0;
	disarm_calls = 0;
	unpair_calls = 0;
	short_id = 0;
	bond_put(NULL);
}

ZTEST(peer_esb, test_device_role_from_boot)
{
	zassert_equal(remappr_phy_get_role(), REMAPPR_PHY_ROLE_DEV);
	zassert_true(beacons_in(30) <= 1, "a mini-hub beaconed while the device link had the radio");
}

ZTEST(peer_esb, test_hub_role_beacons_every_period)
{
	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_HUB));
	zassert_equal(suspend_calls, 1, "the device link is parked first");
	zassert_equal(remappr_phy_get_role(), REMAPPR_PHY_ROLE_HUB);

	/* 8 ms periods: a window each one, not once per 32 ms dwell. */
	zassert_true(beacons_in(80) >= 7, "fewer beacons than periods");
}

ZTEST(peer_esb, test_pairing_window_reaches_the_beacon)
{
	struct remappr_radio_beacon b;

	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_HUB));
	zassert_ok(remappr_peer_hub_pair(30000U));
	k_msleep(20);
	zassert_true(last_beacon(&b));
	zassert_true(b.flags & REMAPPR_RADIO_BEACON_PAIR_OPEN, "window not on air");

	zassert_ok(remappr_peer_hub_pair(0U));
	k_msleep(20);
	zassert_true(last_beacon(&b));
	zassert_false(b.flags & REMAPPR_RADIO_BEACON_PAIR_OPEN, "window still on air");
}

ZTEST(peer_esb, test_device_role_stops_the_hub)
{
	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_HUB));
	k_msleep(20);
	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_DEV));
	zassert_equal(resume_calls, 1, "the device link was not brought back");
	zassert_equal(remappr_phy_get_role(), REMAPPR_PHY_ROLE_DEV);
	k_msleep(1);
	zassert_true(beacons_in(30) <= 1, "the mini-hub kept transmitting");
}

ZTEST(peer_esb, test_link_that_will_not_park_keeps_the_device_role)
{
	suspend_rc = -ETIMEDOUT;
	zassert_equal(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_HUB), -ETIMEDOUT);
	zassert_equal(remappr_phy_get_role(), REMAPPR_PHY_ROLE_DEV,
		      "the radio left the device link that still runs");
}

ZTEST(peer_esb, test_bond_codec_round_trip)
{
	uint8_t blob[REMAPPR_PEER_BOND_LEN];
	struct remappr_peer_bond back;

	remappr_peer_bond_encode(&stored, blob);
	zassert_true(remappr_peer_bond_decode(blob, sizeof(blob), &back));
	zassert_mem_equal(&back, &stored, sizeof(back));

	zassert_false(remappr_peer_bond_decode(blob, sizeof(blob) - 1U, &back), "short record");
	blob[0] = 2U;
	zassert_false(remappr_peer_bond_decode(blob, sizeof(blob), &back), "another format");
	blob[0] = REMAPPR_PEER_BOND_FORMAT;
	blob[3] = 0U;
	zassert_false(remappr_peer_bond_decode(blob, sizeof(blob), &back), "pipe 0");
	zassert_equal(back.link.pipe, 0U, "a refused record leaves nothing behind");
}

/* Both roles see the same bond: what the device link wrote, the hub reads. */
ZTEST(peer_esb, test_bond_views_agree)
{
	const uint8_t own_id[REMAPPR_PAIR_DEVICE_ID_LEN] = {6, 5, 4, 3, 2, 1};
	struct remappr_link_bond l;
	struct remappr_hub_bond h;
	struct remappr_peer_bond b;

	remappr_peer_bond_to_link(&stored, 1U, &l);
	remappr_peer_bond_from_link(&l, own_id, &b);
	zassert_mem_equal(&b, &stored, sizeof(b), "device view loses nothing");

	remappr_peer_bond_to_hub(&stored, &h);
	zassert_equal(h.pipe, 1U);
	zassert_equal(h.short_id, 1U);
	zassert_mem_equal(h.ltk, stored.ltk, sizeof(h.ltk));
	remappr_peer_bond_from_hub(&h, stored.link.addr_base, stored.link.addr_prefix,
				   stored.version, &b);
	zassert_mem_equal(&b, &stored, sizeof(b), "hub view loses nothing");
}

/* A half that paired as the member runs the hub on the bond's address. */
ZTEST(peer_esb, test_hub_runs_on_the_bond_address)
{
	uint8_t base[4];
	uint8_t prefixes[8];

	bond_put(&stored);
	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_HUB));
	k_msleep(20);
	phy_mock_get_hub_addr(base, prefixes);
	zassert_mem_equal(base, stored.link.addr_base, sizeof(base));
	zassert_equal(prefixes[0], REMAPPR_RADIO_PAIR_ADDR_PREFIX);
	zassert_equal(prefixes[1], 0x41, "the bonded pipe keeps its prefix");
	zassert_equal(prefixes[2], 0x42);
}

ZTEST(peer_esb, test_pair_as_hub_opens_the_window)
{
	struct remappr_radio_beacon b;

	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_HUB));
	zassert_ok(remappr_peer_esb_pair(30U));
	k_msleep(20);
	zassert_true(last_beacon(&b));
	zassert_true(b.flags & REMAPPR_RADIO_BEACON_PAIR_OPEN, "window not on air");
	zassert_equal(arm_calls + unpair_calls, 0, "the device link was armed as well");
	zassert_ok(remappr_peer_esb_pair(0U));
}

ZTEST(peer_esb, test_pair_as_device_arms_then_disarms)
{
	zassert_ok(remappr_peer_esb_pair(1U));
	zassert_equal(arm_calls, 1);
	zassert_equal(disarm_calls, 0);
	k_msleep(1100);
	zassert_equal(disarm_calls, 1, "the arm outlived its seconds");

	zassert_ok(remappr_peer_esb_pair(0U));
	zassert_equal(disarm_calls, 2, "0 ends it at once");
}

ZTEST(peer_esb, test_pair_as_bonded_device_forgets_first)
{
	short_id = 1U;
	zassert_ok(remappr_peer_esb_pair(5U));
	zassert_equal(unpair_calls, 1, "one bonded peer per port");
	zassert_equal(arm_calls, 0, "unpair arms by itself");
	zassert_ok(remappr_peer_esb_pair(0U));
}

ZTEST(peer_esb, test_pair_without_a_radio_role)
{
	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_NONE));
	zassert_equal(remappr_peer_esb_pair(5U), -ENODEV);
}

/* ---- D6 part 3: the esb-peer port's radio role and the hub's CTRL pipe ---- */

ZTEST(peer_esb, test_want_role_follows_the_port)
{
	const enum remappr_phy_role H = REMAPPR_PHY_ROLE_HUB, D = REMAPPR_PHY_ROLE_DEV;

	zassert_equal(remappr_peer_esb_want_role(false, true, false, H, 0U, 2000U), D,
		      "a follower runs the device role");
	zassert_equal(remappr_peer_esb_want_role(true, false, false, D, 9000U, 2000U), H,
		      "a coordinator that paired as the hub (or unbonded) runs the hub");
	/* Paired as the member, coordinator, unlinked: device first, then turns. */
	zassert_equal(remappr_peer_esb_want_role(true, true, false, H, 0U, 2000U), D);
	zassert_equal(remappr_peer_esb_want_role(true, true, false, D, 1999U, 2000U), D);
	zassert_equal(remappr_peer_esb_want_role(true, true, false, D, 2000U, 2000U), H);
	zassert_equal(remappr_peer_esb_want_role(true, true, false, H, 4000U, 2000U), D);
	/* Linked, it keeps the role that linked, whichever it is. */
	zassert_equal(remappr_peer_esb_want_role(true, true, true, D, 0U, 2000U), D);
	zassert_equal(remappr_peer_esb_want_role(true, true, true, H, 0U, 2000U), H);
	zassert_equal(remappr_peer_esb_want_role(true, true, true, REMAPPR_PHY_ROLE_NONE, 0U,
						 2000U), D, "no role is never kept");
}

ZTEST(peer_esb, test_bond_names_the_member)
{
	struct remappr_peer_bond b = stored;
	uint8_t devid[8] = {0};

	zassert_false(remappr_peer_bond_is_member(), "unbonded is never the member");
	bond_put(&b);
	zassert_false(remappr_peer_bond_is_member(), "another chip paired as the member");
	(void)hwinfo_get_device_id(devid, sizeof(devid));
	memcpy(b.member_id, &devid[sizeof(devid) - sizeof(b.member_id)], sizeof(b.member_id));
	bond_put(&b);
	zassert_true(remappr_peer_bond_is_member());
}

ZTEST(peer_esb, test_hub_ctrl_needs_a_running_hub)
{
	const uint8_t chunk[] = {0xE3, 0x00, 0x02, 0x11, 0x00};
	uint8_t big[REMAPPR_RADIO_CTRL_MAX + 1] = {0xE3};

	zassert_equal(remappr_peer_hub_send_ctrl(chunk, sizeof(chunk)), -ENODEV);
	zassert_false(remappr_peer_hub_linked());
	zassert_ok(remappr_peer_esb_set_role(REMAPPR_PHY_ROLE_HUB));
	k_msleep(20);
	zassert_ok(remappr_peer_hub_send_ctrl(chunk, sizeof(chunk)),
		   "queued; dropped unsealed without a member");
	zassert_equal(remappr_peer_hub_send_ctrl(big, sizeof(big)), -EINVAL);
	k_msleep(20);
	zassert_false(remappr_peer_hub_linked(), "no member has a session");
}

ZTEST_SUITE(peer_esb, NULL, NULL, before, NULL, NULL);
