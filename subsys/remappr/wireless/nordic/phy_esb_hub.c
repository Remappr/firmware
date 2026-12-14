/*
 * Remappr dongle ESB radio glue (architecture plan §15/§16, M7.3b).
 *
 * The dongle is PRX almost always: bonded devices transmit uplink frames
 * into pipes 1..7 (hardware-ACKed by ESB), unbonded devices send PAIR
 * frames into pipe 0. Once per beacon period the glue flips to PTX for the
 * "beacon window": the §15 sync beacon plus any queued downlink frames
 * (pairing/session handshake responses) go out as no-ACK broadcasts on the
 * well-known pairing/beacon address, then reception resumes on the period's
 * hop channel. Devices listen on that address around tick 0, so downlink
 * frames ride directly behind the beacon instead of ESB ACK payloads —
 * which a mode flip would flush anyway. §6 control-relay downlinks are the
 * exception: they go out ACK'd + auto-retransmitted, unicast to the node's
 * bonded pipe (window_tx_uni).
 *
 * The nRF52840 is a 2 Mbps-class radio, so the grid runs tick_us = 250
 * (4 kHz cap, §15); mode flips are full esb_disable()/esb_init() cycles
 * because the driver has no live PTX/PRX switch. Both are bring-up
 * compromises to revisit at the bench (§16 timing).
 *
 * The ESB peer link (REMAPPR_RADIO_PHY_ACK_LINK, §8.4) uses none of the
 * window: the hub stays PRX and arms one downlink at a time as an ACK
 * payload. ESB keeps a pipe's ACK payload through the device's retransmits
 * and drops it, raising TX_SUCCESS, only when a NEW frame arrives on that
 * pipe: the device heard it. TX_SUCCESS names no pipe and coalesces, so
 * with one armed payload it can only mean that one.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_phy.h>
#include "esb_phy_caps.h"
#include "phy_esb_common.h"

#include <string.h>

#include <esb.h>

#include <zephyr/kernel.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_dongle_radio, LOG_LEVEL_INF);

static const uint8_t addr_base0[4] = REMAPPR_RADIO_PAIR_ADDR_BASE;
static uint8_t addr_base1[4];
static uint8_t addr_prefixes[8];
static uint8_t cur_channel;
static remappr_phy_hub_rx_cb rx_cb;

static K_SEM_DEFINE(tx_done, 0, 1);
/* Set from the last TX completion so an ACK-required unicast downlink can tell a
 * delivered frame (TX_SUCCESS == the node HW-ACKed) from a lost one. */
static volatile bool tx_success;

#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
/* The armed ACK payload's pipe + 1 (0 = none). */
static atomic_t ack_armed;
/* Pipes whose payload ack_drop() flushed: ESB may still mark them as "last
 * ACK carried a payload", so the next payload armed there before a new frame
 * would be dropped unsent. A new frame on the pipe clears the mark. */
static atomic_t ack_stale;
static void (*ack_cb)(uint8_t pipe);

static void hub_ack_delivered(void)
{
	atomic_val_t armed = atomic_set(&ack_armed, 0);

	if (armed != 0 && ack_cb != NULL) {
		ack_cb((uint8_t)(armed - 1));
	}
}
#endif

static void radio_evt_handler(struct esb_evt const *event)
{
	struct esb_payload rx;
	int err;

	switch (event->evt_id) {
	case ESB_EVENT_TX_SUCCESS:
		tx_success = true;
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
		hub_ack_delivered();
#endif
		k_sem_give(&tx_done);
		break;
	case ESB_EVENT_TX_FAILED:
		tx_success = false;
		k_sem_give(&tx_done);
		break;
	case ESB_EVENT_RX_RECEIVED:
		while ((err = esb_read_rx_payload(&rx)) == 0) {
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
			atomic_clear_bit(&ack_stale, rx.pipe);
#endif
			if (rx_cb != NULL && rx.length > 0) {
				rx_cb(rx.pipe, rx.data, rx.length, rx.rssi);
			}
		}
		if (err != -ENODATA) {
			LOG_ERR("RX payload read failed (%d)", err);
		}
		break;
	default:
		break;
	}
}

/* Full re-init: the only way to change ESB mode with the stock driver. The
 * dongle always has both base addresses (pipe 0 pairing + pipes 1..7 bonded)
 * and all 8 prefixes. Shared apply sequence: phy_esb_common.h. */
static int radio_configure(enum esb_mode mode)
{
	return remappr_esb_apply_config(mode, radio_evt_handler, addr_base0,
					addr_base1, addr_prefixes,
					ARRAY_SIZE(addr_prefixes), cur_channel);
}

static int esb_hub_init(const uint8_t base1[4], const uint8_t prefixes[8],
			uint8_t channel, remappr_phy_hub_rx_cb cb)
{
	int err;

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	memcpy(addr_base1, base1, sizeof(addr_base1));
	memcpy(addr_prefixes, prefixes, sizeof(addr_prefixes));
	cur_channel = channel;
	rx_cb = cb;
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	atomic_clear(&ack_armed); /* esb_init() empties the FIFOs */
	atomic_clear(&ack_stale);
#endif

	err = radio_configure(ESB_MODE_PRX);
	if (err) {
		LOG_ERR("ESB PRX bring-up failed (%d)", err);
		return err;
	}

	err = esb_start_rx();
	if (err) {
		LOG_ERR("RX start failed (%d)", err);
	}
	return err;
}

static int esb_hub_window_begin(uint8_t channel)
{
	int err;

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	err = esb_stop_rx();
	if (err) {
		LOG_WRN("RX stop failed (%d)", err);
	}

	cur_channel = channel;
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	atomic_clear(&ack_armed); /* the re-init below drops it */
#endif
	return radio_configure(ESB_MODE_PTX);
}

static int esb_hub_window_tx(const uint8_t *buf, size_t len)
{
	struct esb_payload payload = {
		.pipe = REMAPPR_RADIO_PIPE_PAIRING,
		.noack = true,
		.length = (uint8_t)len,
	};
	int err;

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	if (len == 0 || len > sizeof(payload.data)) {
		return -EINVAL;
	}
	memcpy(payload.data, buf, len);

	k_sem_reset(&tx_done);
	err = esb_write_payload(&payload);
	if (err) {
		return err;
	}

	/* One frame is < 500 µs on air at 2 Mbps; 2 ms is "radio wedged". */
	if (k_sem_take(&tx_done, K_MSEC(2)) != 0) {
		LOG_WRN("TX completion timeout");
		return -ETIMEDOUT;
	}
	return 0;
}

/* ACK-required unicast downlink to a bonded @pipe: ESB auto-retransmits up to
 * the configured count and TX_SUCCESS means the node HW-ACKed. The wait must
 * outlast the retransmit span (count x delay); the broadcast path's 2 ms does
 * not, so allow 5 ms. Returns REMAPPR_PHY_TX_ACKED on delivery, -EIO on no ACK. */
static int esb_hub_window_tx_uni(uint8_t pipe, const uint8_t *buf, size_t len)
{
	struct esb_payload payload = {
		.pipe = pipe,
		.noack = false,
		.length = (uint8_t)len,
	};
	int err;

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	if (len == 0 || len > sizeof(payload.data) ||
	    pipe == REMAPPR_RADIO_PIPE_PAIRING) {
		return -EINVAL;
	}
	memcpy(payload.data, buf, len);

	k_sem_reset(&tx_done);
	err = esb_write_payload(&payload);
	if (err) {
		return err;
	}

	if (k_sem_take(&tx_done, K_MSEC(5)) != 0) {
		LOG_WRN("Unicast TX completion timeout");
		return -ETIMEDOUT;
	}
	return tx_success ? REMAPPR_PHY_TX_ACKED : -EIO;
}

static int esb_hub_window_end(void)
{
	int err;

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	err = radio_configure(ESB_MODE_PRX);
	if (err) {
		return err;
	}
	return esb_start_rx();
}

#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
static void esb_hub_set_ack_cb(void (*cb)(uint8_t pipe))
{
	ack_cb = cb;
}

static int esb_hub_ack_put(uint8_t pipe, const uint8_t *buf, size_t len)
{
	struct esb_payload payload = {
		.pipe = pipe,
		.length = (uint8_t)len,
	};

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	if (len == 0 || len > sizeof(payload.data) ||
	    pipe >= REMAPPR_ESB_CAPS_NUM_PIPES) {
		return -EINVAL;
	}
	if (atomic_test_bit(&ack_stale, pipe) ||
	    !atomic_cas(&ack_armed, 0, (atomic_val_t)pipe + 1)) {
		return -EBUSY;
	}
	memcpy(payload.data, buf, len);

	int err = esb_write_payload(&payload);

	if (err) {
		atomic_clear(&ack_armed);
	}
	return err;
}

static int esb_hub_ack_drop(void)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	atomic_val_t armed = atomic_get(&ack_armed);

	if (armed == 0) {
		return 0;
	}
	/* ESB flushes only while idle; RX resumes at once. */
	(void)esb_stop_rx();
	int err = esb_flush_tx();

	atomic_set_bit(&ack_stale, armed - 1);
	atomic_clear(&ack_armed);
	int back = esb_start_rx();

	return err ? err : back;
}

static int esb_hub_ack_listen(uint8_t channel)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_HUB)) {
		return -EBUSY;
	}
	if (channel == cur_channel) {
		return 0;
	}
	/* Retune while idle; the armed payload stays in the FIFO. */
	(void)esb_stop_rx();
	int err = esb_set_rf_channel(channel);

	if (err == 0) {
		cur_channel = channel;
	}
	int back = esb_start_rx();

	return err ? err : back;
}
#endif

/* ---- PHY-HAL hub vtable (radio_phy.h) ------------------------------------ */

static const struct remappr_phy_caps esb_hub_caps =
	REMAPPR_ESB_PHY_CAPS_INIT("esb");
REMAPPR_ESB_PHY_ASSERT_CAPS();

const struct remappr_phy_hub_api remappr_phy_hub = {
	.caps = &esb_hub_caps,
	.init = esb_hub_init,
	.window_begin = esb_hub_window_begin,
	.window_tx = esb_hub_window_tx,
	.window_tx_uni = esb_hub_window_tx_uni,
	.window_end = esb_hub_window_end,
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	.set_ack_cb = esb_hub_set_ack_cb,
	.ack_put = esb_hub_ack_put,
	.ack_drop = esb_hub_ack_drop,
	.ack_listen = esb_hub_ack_listen,
#endif
};
