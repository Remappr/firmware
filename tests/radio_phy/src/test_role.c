/*
 * One radio, both PHY roles (ESB peer, docs/plans/universal-device-model.md §8.4):
 * remappr_phy_set_role() hands the radio to one role, and every call of the
 * other role's vtable is refused (-EBUSY) without touching it. Runs the mock
 * backend, whose guards match the ESB backend's.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
#include <zephyr/ztest.h>
#include <errno.h>

#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>
#include <remappr/radio_crypto.h>

static const uint8_t base1[4] = {1, 2, 3, 4};
static const uint8_t prefixes[8] = {0x70, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
static const uint8_t frame[4] = {0xA5, 1, 2, 3};

static void on_dev_rx(const uint8_t *d, uint8_t l)
{
	ARG_UNUSED(d);
	ARG_UNUSED(l);
}

static void on_hub_rx(uint8_t pipe, const uint8_t *d, uint8_t l, int8_t rssi)
{
	ARG_UNUSED(pipe);
	ARG_UNUSED(d);
	ARG_UNUSED(l);
	ARG_UNUSED(rssi);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_NONE));
}

ZTEST(radio_phy_role, test_nobody_owns_it_at_first)
{
	zassert_equal(remappr_phy_get_role(), REMAPPR_PHY_ROLE_NONE);
	zassert_equal(remappr_phy_dev.init(on_dev_rx), -EBUSY);
	zassert_equal(remappr_phy_hub.init(base1, prefixes, 5U, on_hub_rx), -EBUSY);
}

ZTEST(radio_phy_role, test_device_role_refuses_the_hub)
{
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV));
	zassert_ok(remappr_phy_dev.init(on_dev_rx));
	zassert_ok(remappr_phy_dev.listen(5U));
	zassert_ok(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_PAIRING, 5U, frame, sizeof(frame)));

	zassert_equal(remappr_phy_hub.init(base1, prefixes, 5U, on_hub_rx), -EBUSY);
	zassert_equal(remappr_phy_hub.window_begin(5U), -EBUSY);
	zassert_equal(remappr_phy_hub.window_tx(frame, sizeof(frame)), -EBUSY);
	zassert_equal(remappr_phy_hub.window_tx_uni(1U, frame, sizeof(frame)), -EBUSY);
	zassert_equal(remappr_phy_hub.window_end(), -EBUSY);
}

ZTEST(radio_phy_role, test_hub_role_refuses_the_device)
{
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_HUB));
	zassert_ok(remappr_phy_hub.init(base1, prefixes, 5U, on_hub_rx));
	zassert_ok(remappr_phy_hub.window_begin(5U));
	zassert_ok(remappr_phy_hub.window_tx(frame, sizeof(frame)));
	zassert_ok(remappr_phy_hub.window_end());

	zassert_equal(remappr_phy_dev.init(on_dev_rx), -EBUSY);
	zassert_equal(remappr_phy_dev.listen(5U), -EBUSY);
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_PAIRING, 5U, frame, sizeof(frame)),
		      -EBUSY);
}

ZTEST(radio_phy_role, test_bond_set_under_the_hub_is_kept)
{
	const struct remappr_pair_link link = {0};

	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_HUB));
	zassert_ok(remappr_phy_dev.set_bond(&link), "a bond is stored whoever owns the radio");

	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV));
	zassert_ok(remappr_phy_dev.init(on_dev_rx));
	zassert_not_equal(remappr_phy_dev.tx(1U, 5U, frame, sizeof(frame)), -ENOTCONN,
			  "the bonded pipe works once the device owns the radio");
}

ZTEST(radio_phy_role, test_unknown_role_is_refused)
{
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV));
	zassert_equal(remappr_phy_set_role((enum remappr_phy_role)3), -EINVAL);
	zassert_equal(remappr_phy_get_role(), REMAPPR_PHY_ROLE_DEV, "the owner is unchanged");
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV), "the same role again is a no-op");
}

ZTEST_SUITE(radio_phy_role, NULL, NULL, before, NULL, NULL);
