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
 * With REMAPPR_RADIO_PHY_ACK_LINK it also models the ESB peer modes
 * (radio_phy.h ptx_init / ack_put): a device frame carries a packet id per
 * pipe, the hub tells a retransmit (same id, same bytes) from a new frame,
 * and the armed ACK payload rides every ACK of the frame that picked it up
 * and is delivered on the next new frame — ESB's rules, including that a
 * device which gives up and sends other bytes makes the hub count it
 * delivered. phy_mock_lose_frames()/phy_mock_lose_acks() inject loss.
 *
 * To turn this into a real backend: replace the loopback bodies with your
 * radio driver calls, fill the caps with your radio's numbers, keep the vtable
 * + REMAPPR_PHY_ASSERT_CAPS, add a Kconfig choice entry + a CMake _ifdef line.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
#define MOCK_PIPES     (REMAPPR_RADIO_MAX_DEVICES + 1U)
#define MOCK_NO_PIPE   0xFFU
#define MOCK_PID_MOD   4U /* ESB: 2-bit packet id */

static bool dev_ptx;                    /* device in transmit-only mode */
static uint8_t dev_pid[MOCK_PIPES];     /* device: id of its last frame */
static uint8_t hub_pid[MOCK_PIPES];     /* hub: id + hash of the last frame heard */
static uint32_t hub_hash[MOCK_PIPES];
static bool hub_heard[MOCK_PIPES];
static void (*hub_ack_cb)(uint8_t pipe);
static struct phy_mock_frame hub_ack;   /* armed payload (pipe MOCK_NO_PIPE = none) */
static bool hub_ack_carried;            /* already rode an ACK */
static uint32_t hub_ack_stale;          /* pipes with a dropped payload, bit per pipe */
static uint8_t lose_frames;
static uint8_t lose_acks;

void phy_mock_lose_frames(uint8_t n)
{
	lose_frames = n;
}

void phy_mock_lose_acks(uint8_t n)
{
	lose_acks = n;
}

static void ack_link_reset(void)
{
	dev_ptx = false;
	memset(dev_pid, 0, sizeof(dev_pid));
	memset(hub_pid, 0, sizeof(hub_pid));
	memset(hub_hash, 0, sizeof(hub_hash));
	memset(hub_heard, 0, sizeof(hub_heard));
	hub_ack_cb = NULL;
	hub_ack.pipe = MOCK_NO_PIPE;
	hub_ack_carried = false;
	hub_ack_stale = 0U;
	lose_frames = 0U;
	lose_acks = 0U;
}
#endif

void phy_mock_reset(void)
{
	dev_rx = NULL;
	hub_rx = NULL;
	dev_channel = -1;
	hub_channel = -1;
	dev_bond_set = false;
	memset(&mock_last_uplink, 0, sizeof(mock_last_uplink));
	memset(&mock_last_downlink, 0, sizeof(mock_last_downlink));
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	ack_link_reset();
#endif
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
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	dev_ptx = false;
#endif
	return 0;
}

#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
static int mock_dev_ptx_init(remappr_phy_rx_cb cb)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
	dev_rx = cb;
	dev_channel = 0;
	dev_ptx = true;
	return 0;
}

/* Stands in for ESB's CRC in its retransmit test (FNV-1a). */
static uint32_t frame_hash(const uint8_t *buf, size_t len)
{
	uint32_t h = 2166136261U;

	for (size_t i = 0; i < len; i++) {
		h = (h ^ buf[i]) * 16777619U;
	}
	return h;
}

/* The hub hears a frame: ESB's PRX rules. The ACK is built first (radio IRQ),
 * the callbacks run after it, as on ESB. Returns true and fills @p ack if the
 * ACK carries the armed payload. */
static bool hub_hears(uint8_t pipe, uint8_t pid, const uint8_t *buf, size_t len,
		      struct phy_mock_frame *ack)
{
	uint32_t hash = frame_hash(buf, len);
	bool fresh = !(hub_heard[pipe] && hub_pid[pipe] == pid && hub_hash[pipe] == hash);
	bool delivered = fresh && hub_ack.pipe == pipe && hub_ack_carried;
	bool carry;

	hub_heard[pipe] = true;
	hub_pid[pipe] = pid;
	hub_hash[pipe] = hash;
	if (delivered) {
		hub_ack.pipe = MOCK_NO_PIPE; /* the device got it */
	}
	carry = hub_ack.pipe == pipe;
	if (carry) {
		hub_ack_carried = true;
		*ack = hub_ack;
	}
	if (delivered && hub_ack_cb != NULL) {
		hub_ack_cb(pipe);
	}
	if (fresh) {
		hub_ack_stale &= ~BIT(pipe);
		hub_rx(pipe, buf, (uint8_t)len, 0);
	}
	return carry;
}

static int mock_ptx_tx(uint8_t out_pipe, uint8_t channel, const uint8_t *buf,
		       size_t len)
{
	uint8_t pid = (uint8_t)((dev_pid[out_pipe] + 1U) % MOCK_PID_MOD);
	struct phy_mock_frame ack;

	if (hub_rx == NULL || hub_channel != (int)channel) {
		return -EIO;
	}
	if (lose_frames > 0U) {
		lose_frames--;
		return -EIO;
	}
	bool carried = hub_hears(out_pipe, pid, buf, len, &ack);

	if (lose_acks > 0U) {
		lose_acks--;
		return -EIO; /* id not taken: the same bytes again = retransmit */
	}
	dev_pid[out_pipe] = pid;
	if (carried && dev_rx != NULL) {
		dev_rx(ack.data, ack.len);
	}
	return 1; /* ACKed on the first attempt */
}
#endif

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
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	if (dev_ptx) {
		return mock_ptx_tx(out_pipe, channel, buf, len);
	}
#endif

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
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	.ptx_init = mock_dev_ptx_init,
#endif
};

/* ---- hub / PRX role ------------------------------------------------------ */

static uint8_t hub_base[4];
static uint8_t hub_prefixes[8];

/* The channel the hub role listens on (-1 = never brought up). */
int phy_mock_get_hub_channel(void)
{
	return hub_channel;
}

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
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	hub_ack.pipe = MOCK_NO_PIPE;
	hub_ack_stale = 0U;
	memset(hub_heard, 0, sizeof(hub_heard));
#endif
	return 0;
}

static int mock_hub_window_begin(uint8_t channel)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	hub_channel = channel;
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	hub_ack.pipe = MOCK_NO_PIPE;
#endif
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

#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
static void mock_hub_set_ack_cb(void (*cb)(uint8_t pipe))
{
	hub_ack_cb = cb;
}

static int mock_hub_ack_put(uint8_t pipe, const uint8_t *buf, size_t len)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	if (len == 0U || len > mock_caps.max_payload || pipe >= MOCK_PIPES) {
		return -EINVAL;
	}
	if (hub_ack.pipe != MOCK_NO_PIPE || (hub_ack_stale & BIT(pipe)) != 0U) {
		return -EBUSY;
	}
	hub_ack.pipe = pipe;
	hub_ack.len = (uint8_t)len;
	memcpy(hub_ack.data, buf, len);
	hub_ack_carried = false;
	return 0;
}

static int mock_hub_ack_drop(void)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	if (hub_ack.pipe != MOCK_NO_PIPE) {
		hub_ack_stale |= BIT(hub_ack.pipe);
		hub_ack.pipe = MOCK_NO_PIPE;
	}
	return 0;
}

static int mock_hub_ack_listen(uint8_t channel)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	hub_channel = channel;
	return 0;
}
#endif

const struct remappr_phy_hub_api remappr_phy_hub = {
	.caps = &mock_caps,
	.init = mock_hub_init,
	.window_begin = mock_hub_window_begin,
	.window_tx = mock_hub_window_tx,
	.window_tx_uni = mock_hub_window_tx_uni,
	.window_end = mock_hub_window_end,
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	.set_ack_cb = mock_hub_set_ack_cb,
	.ack_put = mock_hub_ack_put,
	.ack_drop = mock_hub_ack_drop,
	.ack_listen = mock_hub_ack_listen,
#endif
};
