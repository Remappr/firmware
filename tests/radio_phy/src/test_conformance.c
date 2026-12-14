/*
 * PHY-HAL conformance suite (tests/radio_phy). It binds the active backend's
 * remappr_phy_dev / remappr_phy_hub vtables and asserts the proto's invariants.
 *
 * Two classes of check:
 *  - STRUCTURAL (PHY-agnostic): caps floors, vtable completeness, -ENOTCONN
 *    before set_bond, -EINVAL on bad length, pairing-pipe identity. A real
 *    backend on a host/HW shim must pass these too.
 *  - DELIVERY round-trip: relies on the mock's SYNCHRONOUS loopback. A real
 *    backend delivers RX from an IRQ via a queue, so these are mock-only; a
 *    real backend needs a pump/poll shim before asserting delivery (see
 *    docs/dev/adding-a-radio-backend.md).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
#include <zephyr/ztest.h>
#include <string.h>
#include <errno.h>

#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>
#include <remappr/radio_crypto.h>

static uint8_t dev_rx_buf[REMAPPR_RADIO_PKT_MAX];
static uint8_t dev_rx_len;
static uint8_t hub_rx_pipe;
static uint8_t hub_rx_buf[REMAPPR_RADIO_PKT_MAX];
static uint8_t hub_rx_len;
static int8_t hub_rx_rssi;

static void on_dev_rx(const uint8_t *d, uint8_t l)
{
	dev_rx_len = l;
	memcpy(dev_rx_buf, d, l);
}

static void on_hub_rx(uint8_t pipe, const uint8_t *d, uint8_t l, int8_t rssi)
{
	hub_rx_pipe = pipe;
	hub_rx_len = l;
	hub_rx_rssi = rssi;
	memcpy(hub_rx_buf, d, l);
}

static void reset_all(void)
{
	dev_rx_len = 0;
	hub_rx_pipe = 0xFF;
	hub_rx_len = 0;
	hub_rx_rssi = INT8_MIN;
	memset(dev_rx_buf, 0, sizeof(dev_rx_buf));
	memset(hub_rx_buf, 0, sizeof(hub_rx_buf));
}

static const uint8_t base1[4] = {1, 2, 3, 4};
static const uint8_t prefixes[8] = {0x70, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};

ZTEST(radio_phy, test_caps_floors)
{
	zassert_not_null(remappr_phy_dev.caps, "dev caps NULL");
	zassert_not_null(remappr_phy_hub.caps, "hub caps NULL");

	const struct remappr_phy_caps *dc = remappr_phy_dev.caps;
	const struct remappr_phy_caps *hc = remappr_phy_hub.caps;

	zassert_not_null(dc->name, "dev caps name NULL");
	zassert_true(dc->max_payload >= REMAPPR_RADIO_PKT_MAX, "dev payload too small");
	zassert_true(dc->num_pipes >= REMAPPR_RADIO_MAX_DEVICES + 1U, "dev pipes too few");
	zassert_true(dc->num_channels >= REMAPPR_RADIO_CHANNEL_MAX + 1U, "dev channels too few");
	zassert_true(dc->hw_crc, "dev must provide hw_crc (proto has no sw CRC)");
	zassert_equal(dc->addr_model, REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX, "dev addr model");
	zassert_true(remappr_radio_phy_tick_us(dc) == 125U ||
		     remappr_radio_phy_tick_us(dc) == 250U, "tick out of range");

	zassert_true(hc->max_payload >= REMAPPR_RADIO_PKT_MAX, "hub payload too small");
	zassert_true(hc->num_pipes >= REMAPPR_RADIO_MAX_DEVICES + 1U, "hub pipes too few");
	zassert_true(hc->hw_crc, "hub must provide hw_crc");
	zassert_equal(hc->addr_model, REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX, "hub addr model");
}

ZTEST(radio_phy, test_role_vtables_complete)
{
	zassert_not_null(remappr_phy_dev.init, NULL);
	zassert_not_null(remappr_phy_dev.listen, NULL);
	zassert_not_null(remappr_phy_dev.tx, NULL);
	zassert_not_null(remappr_phy_dev.set_bond, NULL);

	zassert_not_null(remappr_phy_hub.init, NULL);
	zassert_not_null(remappr_phy_hub.window_begin, NULL);
	zassert_not_null(remappr_phy_hub.window_tx, NULL);
	zassert_not_null(remappr_phy_hub.window_end, NULL);
}

ZTEST(radio_phy, test_bonded_tx_before_bond_fails)
{
	reset_all();
	zassert_ok(remappr_phy_dev.init(on_dev_rx), NULL);
	uint8_t f[4] = {0xAA, 0xBB, 0xCC, 0xDD};
	/* Bonded pipe before set_bond() must be rejected (matches ESB backend). */
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_FIRST, 5, f, sizeof(f)),
		      -ENOTCONN, "bonded tx before bond should be -ENOTCONN");
}

ZTEST(radio_phy, test_pipe_is_identity_roundtrip)
{
	reset_all();
	zassert_ok(remappr_phy_hub.init(base1, prefixes, 5, on_hub_rx), NULL);
	zassert_ok(remappr_phy_dev.init(on_dev_rx), NULL);
	zassert_ok(remappr_phy_dev.listen(5), NULL);

	struct remappr_pair_link link = {0};
	link.addr_prefix = 0x11;
	zassert_ok(remappr_phy_dev.set_bond(&link), NULL);

	/* Full-size frame on a bonded pipe arrives byte-identical, tagged, and the
	 * tx() return signals the HW ACK (the dongle PRX heard us) — a positive
	 * REMAPPR_PHY_TX_ACKED, not 0 (radio_phy.h liveness contract). */
	uint8_t f[REMAPPR_RADIO_PKT_MAX];
	for (int i = 0; i < REMAPPR_RADIO_PKT_MAX; i++) {
		f[i] = (uint8_t)(i * 7 + 1);
	}
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_FIRST, 5, f, sizeof(f)),
		      REMAPPR_PHY_TX_ACKED, "bonded TX to a listening hub must HW-ACK");
	zassert_equal(hub_rx_len, sizeof(f), "len mismatch");
	zassert_true(hub_rx_pipe != REMAPPR_RADIO_PIPE_PAIRING, "bonded must not be pipe 0");
	zassert_mem_equal(hub_rx_buf, f, sizeof(f), "payload corrupted");
	/* The RX callback carries the packet's RSSI (radio_phy.h): a backend with no
	 * radio must report the directory's "unknown" 0, never leave it untouched. */
	zassert_equal(hub_rx_rssi, 0, "mock backend must report RSSI 0 (unknown)");

	/* A bonded uplink that reaches no listener (hub parked elsewhere) gets no
	 * ACK -> -EIO, never the ACK sentinel. This is the dead-peer signal the
	 * link core relies on to keep beacon-loss detection honest. */
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_FIRST, 9, f, sizeof(f)),
		      -EIO, "bonded TX with no listening hub must report no-ACK");
}

ZTEST(radio_phy, test_pairing_pipe_and_overcap)
{
	reset_all();
	zassert_ok(remappr_phy_hub.init(base1, prefixes, 5, on_hub_rx), NULL);
	zassert_ok(remappr_phy_dev.init(on_dev_rx), NULL);
	zassert_ok(remappr_phy_dev.listen(5), NULL);

	uint8_t pf[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	zassert_ok(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_PAIRING, 5, pf, sizeof(pf)), NULL);
	zassert_equal(hub_rx_pipe, REMAPPR_RADIO_PIPE_PAIRING, "pairing must be pipe 0");

	/* Over-cap and zero length are rejected. */
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_PAIRING, 5, pf, 0),
		      -EINVAL, "zero len");
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_PAIRING, 5, pf,
					 (size_t)remappr_phy_dev.caps->max_payload + 1U),
		      -EINVAL, "over cap");
}

ZTEST(radio_phy, test_beacon_broadcast_and_channel_discipline)
{
	reset_all();
	zassert_ok(remappr_phy_dev.init(on_dev_rx), NULL);
	zassert_ok(remappr_phy_dev.listen(9), NULL);
	zassert_ok(remappr_phy_hub.init(base1, prefixes, 9, on_hub_rx), NULL);

	uint8_t beacon[12];
	for (int i = 0; i < 12; i++) {
		beacon[i] = (uint8_t)(0x10 + i);
	}

	/* Beacon on the device's channel is delivered (no pipe addressing). */
	zassert_ok(remappr_phy_hub.window_begin(9), NULL);
	zassert_ok(remappr_phy_hub.window_tx(beacon, sizeof(beacon)), NULL);
	zassert_equal(dev_rx_len, sizeof(beacon), "beacon not delivered");
	zassert_mem_equal(dev_rx_buf, beacon, sizeof(beacon), "beacon corrupted");
	zassert_ok(remappr_phy_hub.window_end(), NULL);

	/* Park the device elsewhere: a beacon on ch 9 must NOT reach it. */
	reset_all();
	zassert_ok(remappr_phy_dev.init(on_dev_rx), NULL);
	zassert_ok(remappr_phy_dev.listen(20), NULL);
	zassert_ok(remappr_phy_hub.init(base1, prefixes, 9, on_hub_rx), NULL);
	zassert_ok(remappr_phy_hub.window_begin(9), NULL);
	zassert_ok(remappr_phy_hub.window_tx(beacon, sizeof(beacon)), NULL);
	zassert_equal(dev_rx_len, 0, "beacon leaked across channels");
}

ZTEST_SUITE(radio_phy, NULL, NULL, NULL, NULL, NULL);
