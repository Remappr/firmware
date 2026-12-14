// Pattern check: no GoF pattern (-) — rejected — ztest cases against the mock PHY, no design surface.
/*
 * ESB peer ACK-payload modes of the PHY (docs/plans/universal-device-model.md §8.4,
 * D6 part 8a), on the mock backend: the device transmit-only, the hub in
 * receive with one armed ACK payload, delivered on the device's next new
 * frame. One test process plays both ends, so the role switches between the
 * device's tx() (owner DEV) and the hub's ops (owner HUB); the mock keeps
 * each end's state across a switch, as the two DKs would.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
#include <zephyr/ztest.h>
#include <errno.h>
#include <string.h>

#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>
#include <remappr/radio_crypto.h>

void phy_mock_reset(void);
void phy_mock_lose_frames(uint8_t n);
void phy_mock_lose_acks(uint8_t n);

#define CH 5U

static const uint8_t base1[4] = {1, 2, 3, 4};
static const uint8_t prefixes[8] = {0x70, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
static const uint8_t f1[3] = {0x10, 1, 1};
static const uint8_t f2[3] = {0x10, 2, 2};
static const uint8_t f3[3] = {0x10, 3, 3};
static const uint8_t dl_a[2] = {0xA0, 0xAA};
static const uint8_t dl_b[2] = {0xB0, 0xBB};

static int hub_frames;      /* new frames the hub got */
static uint8_t hub_pipe;
static int dev_acks;        /* ACK payloads the device got */
static uint8_t dev_got[REMAPPR_RADIO_PKT_MAX];
static int delivered;       /* delivered callbacks */
static uint8_t delivered_pipe;

static void on_dev_rx(const uint8_t *d, uint8_t l)
{
	dev_acks++;
	memcpy(dev_got, d, l);
}

static void on_hub_rx(uint8_t pipe, const uint8_t *d, uint8_t l, int8_t rssi)
{
	ARG_UNUSED(d);
	ARG_UNUSED(l);
	ARG_UNUSED(rssi);
	hub_frames++;
	hub_pipe = pipe;
}

static void on_delivered(uint8_t pipe)
{
	delivered++;
	delivered_pipe = pipe;
}

/* The hub's op runs as the hub; the radio goes back to the device after. */
static int as_hub_put(uint8_t pipe, const uint8_t *buf, size_t len)
{
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_HUB));
	int r = remappr_phy_hub.ack_put(pipe, buf, len);

	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV));
	return r;
}

static int as_hub_drop(void)
{
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_HUB));
	int r = remappr_phy_hub.ack_drop();

	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV));
	return r;
}

static int send(const uint8_t *f)
{
	return remappr_phy_dev.tx(1U, CH, f, 3U);
}

static void before(void *f)
{
	const struct remappr_pair_link link = {0};

	ARG_UNUSED(f);
	phy_mock_reset();
	hub_frames = 0;
	dev_acks = 0;
	delivered = 0;
	memset(dev_got, 0, sizeof(dev_got));

	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_HUB));
	zassert_ok(remappr_phy_hub.init(base1, prefixes, CH, on_hub_rx));
	remappr_phy_hub.set_ack_cb(on_delivered);
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV));
	zassert_ok(remappr_phy_dev.ptx_init(on_dev_rx));
	zassert_ok(remappr_phy_dev.set_bond(&link));
}

ZTEST(radio_phy_ack, test_frame_reaches_hub_with_its_pipe)
{
	zassert_true(send(f1) >= 1, "an ACKed send returns its attempt count");
	zassert_equal(hub_frames, 1);
	zassert_equal(hub_pipe, 1U);
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_PAIRING, CH, f2, 3U), 1,
		      "the pairing pipe is ACKed too in transmit-only mode");
	zassert_equal(hub_pipe, 0U);
	zassert_equal(dev_acks, 0, "no payload armed: empty ACKs");
}

ZTEST(radio_phy_ack, test_payload_rides_ack_and_next_frame_delivers_it)
{
	zassert_ok(as_hub_put(1U, dl_a, sizeof(dl_a)));
	zassert_equal(as_hub_put(1U, dl_b, sizeof(dl_b)), -EBUSY, "one armed at a time");
	zassert_equal(as_hub_put(2U, dl_b, sizeof(dl_b)), -EBUSY, "on any pipe");

	zassert_equal(send(f1), 1);
	zassert_equal(dev_acks, 1);
	zassert_mem_equal(dev_got, dl_a, sizeof(dl_a));
	zassert_equal(delivered, 0, "not proven yet: the ACK may have been lost");

	zassert_equal(send(f2), 1);
	zassert_equal(delivered, 1, "a new frame proves the device got it");
	zassert_equal(delivered_pipe, 1U);
	zassert_equal(dev_acks, 1, "the payload went out once");
	zassert_equal(hub_frames, 2);
	zassert_ok(as_hub_put(1U, dl_b, sizeof(dl_b)), "free again");
}

ZTEST(radio_phy_ack, test_lost_ack_then_same_bytes_is_a_retransmit)
{
	zassert_ok(as_hub_put(1U, dl_a, sizeof(dl_a)));
	phy_mock_lose_acks(1U);
	zassert_equal(send(f1), -EIO);
	zassert_equal(hub_frames, 1, "the hub heard it");
	zassert_equal(dev_acks, 0);

	zassert_equal(send(f1), 1);
	zassert_equal(hub_frames, 1, "same bytes after -EIO: a retransmit, not new");
	zassert_equal(delivered, 0, "the payload is kept");
	zassert_equal(dev_acks, 1, "and repeated in this ACK");
	zassert_mem_equal(dev_got, dl_a, sizeof(dl_a));

	zassert_equal(send(f2), 1);
	zassert_equal(delivered, 1);
}

ZTEST(radio_phy_ack, test_lost_ack_then_other_bytes_counts_as_delivered)
{
	/* The contract's known hole (radio_phy.h ptx_init): the follower core
	 * must resend the same frame after -EIO. */
	zassert_ok(as_hub_put(1U, dl_a, sizeof(dl_a)));
	phy_mock_lose_acks(1U);
	zassert_equal(send(f1), -EIO);
	zassert_equal(send(f2), 1);
	zassert_equal(delivered, 1);
	zassert_equal(dev_acks, 0, "the device never got it");
	zassert_equal(hub_frames, 2);
}

ZTEST(radio_phy_ack, test_lost_frame_resent_is_new_to_the_hub)
{
	phy_mock_lose_frames(1U);
	zassert_equal(send(f1), -EIO);
	zassert_equal(hub_frames, 0);
	zassert_equal(send(f1), 1);
	zassert_equal(hub_frames, 1);
}

ZTEST(radio_phy_ack, test_payload_armed_from_callback_rides_the_next_ack)
{
	zassert_ok(as_hub_put(1U, dl_a, sizeof(dl_a)));
	zassert_equal(send(f1), 1);
	zassert_equal(send(f2), 1);
	zassert_equal(delivered, 1);
	zassert_ok(as_hub_put(1U, dl_b, sizeof(dl_b)));
	zassert_equal(dev_acks, 1, "f2's ACK was built before dl_b was armed");
	zassert_equal(send(f3), 1);
	zassert_equal(dev_acks, 2);
	zassert_mem_equal(dev_got, dl_b, sizeof(dl_b));
}

ZTEST(radio_phy_ack, test_drop_blocks_its_pipe_until_a_new_frame)
{
	zassert_ok(as_hub_put(0U, dl_a, sizeof(dl_a)));
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_PAIRING, CH, f1, 3U), 1);
	zassert_ok(as_hub_drop());
	zassert_equal(delivered, 0, "dropped, not delivered");
	zassert_equal(as_hub_put(0U, dl_b, sizeof(dl_b)), -EBUSY,
		      "ESB may still count the dropped one as carried");
	zassert_ok(as_hub_drop(), "nothing armed: no-op");

	zassert_ok(as_hub_put(1U, dl_b, sizeof(dl_b)), "other pipes are free");
	zassert_ok(as_hub_drop());
	zassert_equal(remappr_phy_dev.tx(REMAPPR_RADIO_PIPE_PAIRING, CH, f2, 3U), 1);
	zassert_equal(dev_acks, 1, "only the first ACK carried a payload");
	zassert_ok(as_hub_put(0U, dl_b, sizeof(dl_b)), "a new frame clears the mark");
}

ZTEST(radio_phy_ack, test_channels_and_payload_survive_a_retune)
{
	zassert_ok(as_hub_put(1U, dl_a, sizeof(dl_a)));
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_HUB));
	zassert_ok(remappr_phy_hub.ack_listen(7U));
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV));

	zassert_equal(send(f1), -EIO, "hub moved: no ACK on the old channel");
	zassert_equal(hub_frames, 0);
	zassert_ok(remappr_phy_dev.listen(7U));
	zassert_equal(remappr_phy_dev.tx(1U, 7U, f1, 3U), 1);
	zassert_equal(dev_acks, 1, "the armed payload stayed through the retune");
}

ZTEST(radio_phy_ack, test_guards)
{
	zassert_equal(remappr_phy_dev.tx(1U, CH, f1, 0U), -EINVAL);
	zassert_equal(remappr_phy_hub.ack_put(1U, dl_a, sizeof(dl_a)), -EBUSY,
		      "the device owns the radio");
	zassert_equal(remappr_phy_hub.ack_drop(), -EBUSY);
	zassert_equal(remappr_phy_hub.ack_listen(CH), -EBUSY);

	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_HUB));
	zassert_equal(remappr_phy_dev.ptx_init(on_dev_rx), -EBUSY);
	zassert_equal(remappr_phy_hub.ack_put(1U, dl_a, 0U), -EINVAL);
	zassert_equal(remappr_phy_hub.ack_put(REMAPPR_RADIO_MAX_DEVICES + 1U, dl_a, 2U),
		      -EINVAL);

	phy_mock_reset();
	zassert_ok(remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV));
	zassert_ok(remappr_phy_dev.ptx_init(on_dev_rx));
	zassert_equal(send(f1), -ENOTCONN, "no bond: no bonded pipe");
}

ZTEST_SUITE(radio_phy_ack, NULL, NULL, before, NULL, NULL);
