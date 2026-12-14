/*
 * LOCAL radio backend (§13 single-chip tier): in-process ESB on this SoC.
 *
 * The device is PRX by default — listening for the dongle's sync beacons and
 * the handshake frames that ride behind them, all broadcast on the
 * well-known pairing/beacon address (M7.3b dongle glue). Each uplink
 * transmission flips to PTX, sends one frame (hardware-ACKed by the dongle's
 * PRX on bonded pipes) and flips straight back. Like the dongle, every flip
 * is a full esb_disable()/esb_init() because the driver has no live mode
 * switch — a bring-up compromise to revisit at the bench (§16).
 *
 * The ESB peer follower (REMAPPR_RADIO_PHY_ACK_LINK, §8.4) instead runs
 * transmit-only after ptx_init(): every frame goes out with ACK and ESB's
 * auto-retransmit, the hub's downlinks come back as ACK payloads, and the
 * radio never re-inits between frames.
 *
 * Local pipe map: pipe 0 = pairing/beacon address (fixed), pipe 1 = the
 * bonded address assigned at pairing. The core's dongle-side pipe numbers
 * (1..7) all map onto local pipe 1.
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
LOG_MODULE_REGISTER(remappr_radio_local, CONFIG_REMAPPR_RADIO_LINK_SVC_LOG_LEVEL);

static const uint8_t pair_base[4] = REMAPPR_RADIO_PAIR_ADDR_BASE;
static uint8_t bond_base[4];
static uint8_t prefixes[2] = {REMAPPR_RADIO_PAIR_ADDR_PREFIX, 0};
static bool bond_set;
static uint8_t cur_channel;
/* Power SLEEP: ESB is disabled; the next listen()/tx() brings it back up. */
static bool radio_off;
static remappr_phy_rx_cb rx_cb;

/* tx_hold(): the next bonded tx() stays PTX (hold_req); the radio is idle in
 * PTX after such a tx() (held) until listen() or a tx() without the hold. Each
 * PTX<->PRX flip is a full esb re-init (~0.6 ms), which capped 1 ms polls at
 * one every ~2.3 ms on HW. */
static bool hold_req;
static bool held;

static K_SEM_DEFINE(tx_done, 0, 1);
/* Latched by the TX-completion IRQ, read by esb_dev_tx after tx_done: true iff
 * the dongle's PRX returned a hardware ACK (bonded-pipe liveness proof). */
static volatile bool tx_acked;

#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
/* Transmit-only since ptx_init(), until the next init(). */
static bool ptx_mode;
/* ESB's attempt count for the last ACKed frame. */
static volatile uint32_t tx_attempts;
#endif

static void radio_evt_handler(struct esb_evt const *event)
{
	struct esb_payload rx;
	int err;

	switch (event->evt_id) {
	case ESB_EVENT_TX_SUCCESS:
		tx_acked = true;
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
		tx_attempts = event->tx_attempts;
#endif
		k_sem_give(&tx_done);
		break;
	case ESB_EVENT_TX_FAILED:
		tx_acked = false;
		k_sem_give(&tx_done);
		break;
	case ESB_EVENT_RX_RECEIVED:
		while ((err = esb_read_rx_payload(&rx)) == 0) {
			if (rx_cb != NULL && rx.length > 0) {
				rx_cb(rx.data, rx.length);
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

static int radio_configure(enum esb_mode mode)
{
	/* base_1/prefix[1] only exist once bonded (pipe 1); before that just the
	 * pairing pipe 0. Shared apply sequence: phy_esb_common.h. */
	return remappr_esb_apply_config(mode, radio_evt_handler, pair_base,
					bond_set ? bond_base : NULL, prefixes,
					bond_set ? 2U : 1U, cur_channel);
}

#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
static int esb_dev_ptx_init(remappr_phy_rx_cb cb)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
	rx_cb = cb;
	ptx_mode = true;
	radio_off = false;
	return radio_configure(ESB_MODE_PTX);
}

/* PTX is idle between frames: retune in place, or come back from sleep. */
static int ptx_tune(uint8_t channel)
{
	if (radio_off) {
		cur_channel = channel;
		radio_off = false;
		return radio_configure(ESB_MODE_PTX);
	}
	if (channel == cur_channel) {
		return 0;
	}
	int err = esb_set_rf_channel(channel);

	if (err == 0) {
		cur_channel = channel;
	}
	return err;
}

static int ptx_tx(uint8_t pipe, uint8_t channel, const uint8_t *buf, size_t len)
{
	struct esb_payload payload = {
		.pipe = (pipe == REMAPPR_RADIO_PIPE_PAIRING) ? 0U : 1U,
		.length = (uint8_t)len,
	};

	if (len == 0 || len > sizeof(payload.data)) {
		return -EINVAL;
	}
	if (payload.pipe == 1U && !bond_set) {
		return -ENOTCONN;
	}
	int err = ptx_tune(channel);

	if (err) {
		return err;
	}
	memcpy(payload.data, buf, len);

	k_sem_reset(&tx_done);
	tx_acked = false;
	err = esb_write_payload(&payload); /* starts at once (TXMODE_AUTO) */
	if (err) {
		return err;
	}
	/* 4 attempts x (frame + 600 µs retransmit delay) < 5 ms; 10 ms = wedged. */
	if (k_sem_take(&tx_done, K_MSEC(10)) != 0) {
		LOG_WRN("PTX completion timeout");
		(void)radio_configure(ESB_MODE_PTX); /* clean FIFO, idle */
		return -ETIMEDOUT;
	}
	if (tx_acked) {
		return (int)MAX(tx_attempts, 1U);
	}
	/* ESB keeps a failed frame at the FIFO head: drop it, and rewind the
	 * packet id so the same bytes sent again are a retransmit to the hub
	 * (radio_phy.h ptx_init). */
	(void)esb_pop_tx();
	(void)esb_reuse_pid(payload.pipe);
	return -EIO;
}
#endif

static int esb_dev_init(remappr_phy_rx_cb cb)
{
	int err;

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
	rx_cb = cb;
	held = false;
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	ptx_mode = false;
#endif

	err = radio_configure(ESB_MODE_PRX);
	if (err) {
		LOG_ERR("ESB PRX bring-up failed (%d)", err);
		return err;
	}
	return esb_start_rx();
}

/* Back from radio_off: the full bring-up, on @p channel, receiving. */
static int radio_back_on(uint8_t channel)
{
	held = false;
	cur_channel = channel;
	int err = radio_configure(ESB_MODE_PRX);

	if (err) {
		return err;
	}
	radio_off = false;
	return esb_start_rx();
}

static int esb_dev_sleep(void)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
	esb_disable();
	radio_off = true;
	held = false;
	return 0;
}

static int esb_dev_tx_hold(bool hold)
{
	hold_req = hold;
	return 0;
}

static int esb_dev_listen(uint8_t channel)
{
	int err;

	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	if (ptx_mode) {
		return ptx_tune(channel);
	}
#endif
	if (radio_off) {
		return radio_back_on(channel);
	}
	if (held) {
		/* Idle in PTX after a held tx(): back to receive. */
		held = false;
		cur_channel = channel;
		err = radio_configure(ESB_MODE_PRX);
		return err ? err : esb_start_rx();
	}
	if (channel == cur_channel) {
		return 0;
	}

	/* The radio must be idle to retune (PRX). */
	err = esb_stop_rx();
	if (err) {
		return err;
	}
	cur_channel = channel;
	err = esb_set_rf_channel(channel);
	if (err) {
		return err;
	}
	return esb_start_rx();
}

static int esb_dev_tx(uint8_t pipe, uint8_t channel,
		      const uint8_t *buf, size_t len)
{
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return -EBUSY;
	}
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	if (ptx_mode) {
		return ptx_tx(pipe, channel, buf, len);
	}
#endif
	if (radio_off) {
		int err = radio_back_on(channel);

		if (err) {
			return err;
		}
	}
	struct esb_payload payload = {
		/* Dongle pipes 1..7 all live on our local pipe 1. */
		.pipe = (pipe == REMAPPR_RADIO_PIPE_PAIRING) ? 0U : 1U,
		.noack = (pipe == REMAPPR_RADIO_PIPE_PAIRING),
		.length = (uint8_t)len,
	};
	int err;

	if (len == 0 || len > sizeof(payload.data)) {
		return -EINVAL;
	}
	if (payload.pipe == 1U && !bond_set) {
		return -ENOTCONN;
	}
	memcpy(payload.data, buf, len);

	if (!held) {
		(void)esb_stop_rx();
		cur_channel = channel;
		err = radio_configure(ESB_MODE_PTX);
		if (err) {
			return err;
		}
	} else if (channel != cur_channel) {
		err = esb_set_rf_channel(channel); /* PTX is idle between frames */
		if (err) {
			return err;
		}
		cur_channel = channel;
	}

	bool acked = false;
	bool timed_out = false;

	k_sem_reset(&tx_done);
	tx_acked = false;
	err = esb_write_payload(&payload);
	if (err == 0) {
		if (k_sem_take(&tx_done, K_MSEC(5)) != 0) {
			LOG_WRN("TX completion timeout");
			err = -ETIMEDOUT;
			timed_out = true;
		} else {
			acked = tx_acked; /* ordered after the sem give */
		}
	}

	int back = 0;

	if (hold_req && payload.pipe == 1U && !timed_out) {
		held = true;
		if (err == 0 && !acked) {
			(void)esb_pop_tx(); /* ESB keeps a failed frame at the FIFO head */
		}
	} else {
		held = false;
		back = radio_configure(ESB_MODE_PRX);
		if (back == 0) {
			back = esb_start_rx();
		}
	}

	/* Pairing/beacon pipe is no-ACK: keep the legacy 0-on-success contract. */
	if (payload.pipe == 0U) {
		return err ? err : back;
	}
	/* Bonded pipe: the HW ACK is a liveness proof the link core uses to hold
	 * beacon supervision through our own-TX deaf windows (§15). Distinguish
	 * "sent but no ACK" (-EIO, real loss, benign) from a write/driver error. */
	if (err) {
		return err;
	}
	if (!acked) {
		return -EIO;
	}
	return back ? back : REMAPPR_PHY_TX_ACKED;
}

static int esb_dev_set_bond(const struct remappr_pair_link *link)
{
	memcpy(bond_base, link->addr_base, sizeof(bond_base));
	prefixes[1] = link->addr_prefix;
	bond_set = true;
	if (!REMAPPR_PHY_OWNS(REMAPPR_PHY_ROLE_DEV)) {
		return 0; /* kept; the next init() programs it */
	}
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	if (ptx_mode) {
		/* Idle between frames; asleep, the wake-up programs it. */
		return radio_off ? 0 : radio_configure(ESB_MODE_PTX);
	}
#endif

	/* Re-program the radio with the new pipe (PRX restart). */
	(void)esb_stop_rx();
	held = false;

	int err = radio_configure(ESB_MODE_PRX);

	if (err) {
		return err;
	}
	return esb_start_rx();
}

/* ---- PHY-HAL device vtable (radio_phy.h) --------------------------------- */

static const struct remappr_phy_caps esb_dev_caps =
	REMAPPR_ESB_PHY_CAPS_INIT("esb");
REMAPPR_ESB_PHY_ASSERT_CAPS();

const struct remappr_phy_dev_api remappr_phy_dev = {
	.caps = &esb_dev_caps,
	.init = esb_dev_init,
	.listen = esb_dev_listen,
	.tx = esb_dev_tx,
	.set_bond = esb_dev_set_bond,
	.sleep = esb_dev_sleep,
	.tx_hold = esb_dev_tx_hold,
#if defined(CONFIG_REMAPPR_RADIO_PHY_ACK_LINK)
	.ptx_init = esb_dev_ptx_init,
#endif
};
