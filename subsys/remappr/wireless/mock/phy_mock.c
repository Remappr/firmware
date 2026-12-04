/*
 * phy_mock.c — native_sim loopback PHY (radio_phy.h reference + test backend).
 *
 * The drop-in TEMPLATE a new-radio author copies, and the backend the
 * conformance suite (tests/radio_phy) compiles directly. It implements BOTH
 * roles against an in-process software channel model — no <esb.h>, no
 * hardware. A device tx() on channel c reaches the hub rx_cb iff the hub is
 * listening on c; a hub window_tx() on channel c reaches the device rx_cb iff
 * the device is listening on c. It publishes ESB-mirroring caps so it passes
 * the same REMAPPR_PHY_ASSERT_CAPS() and conformance assertions.
 *
 * NOTE: this mock delivers RX SYNCHRONOUSLY (inline in tx/window_tx). A real
 * radio delivers from an IRQ via a queue; validating a real backend's delivery
 * therefore needs a host/HW shim, not this suite — see
 * docs/dev/adding-a-radio-backend.md. The conformance suite's STRUCTURAL
 * assertions (caps floors, vtable completeness, -ENOTCONN/-EINVAL, channel
 * discipline) are PHY-agnostic; the round-trip delivery checks are mock-only.
 *
 * To turn this into a real backend: replace the loopback bodies with your
 * radio driver calls, fill the caps with your radio's numbers, keep the vtable
 * + REMAPPR_PHY_ASSERT_CAPS, add a Kconfig choice entry + a CMake _ifdef line.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>

#include <string.h>
#include <errno.h>

#include <zephyr/kernel.h>

/* ---- shared software channel model --------------------------------------- */

static remappr_phy_rx_cb     dev_rx;
static remappr_phy_hub_rx_cb hub_rx;
static int dev_channel = -1;     /* channel the device RX is parked on */
static int hub_channel = -1;     /* channel the hub RX is parked on */
static bool dev_bond_set;

/* Test-visible inspection of the last frame each way (host-only). */
struct phy_mock_frame {
	uint8_t pipe;
	uint8_t len;
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};
static struct phy_mock_frame mock_last_uplink;   /* device -> hub */
static struct phy_mock_frame mock_last_downlink; /* hub -> device */

void phy_mock_reset(void)
{
	dev_rx = NULL;
	hub_rx = NULL;
	dev_channel = -1;
	hub_channel = -1;
	dev_bond_set = false;
	memset(&mock_last_uplink, 0, sizeof(mock_last_uplink));
	memset(&mock_last_downlink, 0, sizeof(mock_last_downlink));
}

const struct phy_mock_frame *phy_mock_get_last_uplink(void)
{
	return &mock_last_uplink;
}

const struct phy_mock_frame *phy_mock_get_last_downlink(void)
{
	return &mock_last_downlink;
}

/* ---- caps (ESB-mirroring so it conforms) --------------------------------- */

static const struct remappr_phy_caps mock_caps = {
	.name = "mock",
	.max_payload = REMAPPR_RADIO_PKT_MAX,
	.num_pipes = REMAPPR_RADIO_MAX_DEVICES + 1U,
	.num_channels = REMAPPR_RADIO_CHANNEL_MAX + 1U,
	.rate_bps = 2000000U,
	.hw_crc = true,
	.hw_ack = true,
	.addr_model = REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX,
};
REMAPPR_PHY_ASSERT_CAPS(REMAPPR_RADIO_PKT_MAX, REMAPPR_RADIO_MAX_DEVICES + 1U,
			REMAPPR_PHY_ADDR_PIPE_BASE_PREFIX, 1);

/* ---- device / PTX role --------------------------------------------------- */

static int mock_dev_init(remappr_phy_rx_cb cb)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
	dev_rx = cb;
	dev_channel = 0; /* park on the pairing/beacon address channel */
	return 0;
}

static int mock_dev_listen(uint8_t channel)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
	dev_channel = channel;
	return 0;
}

static int mock_dev_tx(uint8_t pipe, uint8_t channel, const uint8_t *buf,
		       size_t len)
{
	uint8_t out_pipe;

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
	if (len == 0U || len > mock_caps.max_payload) {
		return -EINVAL;
	}
	if (pipe != REMAPPR_RADIO_PIPE_PAIRING && !dev_bond_set) {
		return -ENOTCONN;
	}

	/* Bonded uplinks collapse onto pipe 1 (the device has one peer); the
	 * pairing pipe stays 0 — mirrors the ESB backend's pipe mapping. */
	out_pipe = (pipe == REMAPPR_RADIO_PIPE_PAIRING) ? 0U : 1U;

	mock_last_uplink.pipe = out_pipe;
	mock_last_uplink.len = (uint8_t)len;
	memcpy(mock_last_uplink.data, buf, len);

	bool delivered = (hub_rx != NULL && hub_channel == (int)channel);

	if (delivered) {
		/* No radio, so no measurement: 0 is the "unknown" RSSI the node
		 * directory already defaults to. */
		hub_rx(out_pipe, buf, (uint8_t)len, 0);
	}

	/* Mirror the ESB tx() return contract (radio_phy.h): the no-ACK pairing
	 * pipe returns 0; a bonded uplink that reached a listening hub is HW-ACKed
	 * (REMAPPR_PHY_TX_ACKED), and one that found no listener is -EIO (no ACK). */
	if (pipe == REMAPPR_RADIO_PIPE_PAIRING) {
		return 0;
	}
	return delivered ? REMAPPR_PHY_TX_ACKED : -EIO;
}

static int mock_dev_set_bond(const struct remappr_pair_link *link)
{
	/* Kept whoever owns the radio, as the ESB backend does: nothing to program. */
	(void)link;
	dev_bond_set = true;
	return 0;
}

const struct remappr_phy_dev_api remappr_phy_dev = {
	.caps = &mock_caps,
	.init = mock_dev_init,
	.listen = mock_dev_listen,
	.tx = mock_dev_tx,
	.set_bond = mock_dev_set_bond,
};

/* ---- hub / PRX role ------------------------------------------------------ */

static uint8_t hub_base[4];
static uint8_t hub_prefixes[8];

/* The addresses the hub role was last brought up on. */
void phy_mock_get_hub_addr(uint8_t base[4], uint8_t prefixes[8])
{
	memcpy(base, hub_base, sizeof(hub_base));
	memcpy(prefixes, hub_prefixes, sizeof(hub_prefixes));
}

static int mock_hub_init(const uint8_t base1[4], const uint8_t prefixes[8],
			 uint8_t channel, remappr_phy_hub_rx_cb cb)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	memcpy(hub_base, base1, sizeof(hub_base));
	memcpy(hub_prefixes, prefixes, sizeof(hub_prefixes));
	hub_rx = cb;
	hub_channel = channel;
	return 0;
}

static int mock_hub_window_begin(uint8_t channel)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	hub_channel = channel;
	return 0;
}

static int mock_hub_window_tx(const uint8_t *buf, size_t len)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	if (len == 0U || len > mock_caps.max_payload) {
		return -EINVAL;
	}
	mock_last_downlink.pipe = REMAPPR_RADIO_PIPE_PAIRING;
	mock_last_downlink.len = (uint8_t)len;
	memcpy(mock_last_downlink.data, buf, len);

	/* No-ACK broadcast on the pairing/beacon address. */
	if (dev_rx != NULL && dev_channel == hub_channel) {
		dev_rx(buf, (uint8_t)len);
	}
	return 0;
}

/* ACK-required unicast downlink: mirror mock_hub_window_tx but record the target
 * pipe and report an ACK (the single mock device is always "reachable"). */
static int mock_hub_window_tx_uni(uint8_t pipe, const uint8_t *buf, size_t len)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	if (len == 0U || len > mock_caps.max_payload ||
	    pipe == REMAPPR_RADIO_PIPE_PAIRING) {
		return -EINVAL;
	}
	mock_last_downlink.pipe = pipe;
	mock_last_downlink.len = (uint8_t)len;
	memcpy(mock_last_downlink.data, buf, len);

	if (dev_rx != NULL && dev_channel == hub_channel) {
		dev_rx(buf, (uint8_t)len);
	}
	return REMAPPR_PHY_TX_ACKED;
}

static int mock_hub_window_end(void)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	return 0;
}

const struct remappr_phy_hub_api remappr_phy_hub = {
	.caps = &mock_caps,
	.init = mock_hub_init,
	.window_begin = mock_hub_window_begin,
	.window_tx = mock_hub_window_tx,
	.window_tx_uni = mock_hub_window_tx_uni,
	.window_end = mock_hub_window_end,
};
