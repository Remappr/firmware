/*
 * ESB peer link, D6 part 2a (docs/universal-device-model.md §8.4): the role
 * glue hands the one radio between the device link and the coordinator's
 * mini-hub, and the mini-hub beacons every period on its own thread. Runs the
 * real peer_esb.c / peer_hub.c / phy_role.c over the mock PHY; the device link
 * is a fake that records how it was parked.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/ztest.h>
#include <errno.h>
#include <string.h>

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

ZTEST_SUITE(peer_esb, NULL, NULL, before, NULL, NULL);
