// Pattern check: Strategy (Tier 1) — extended — a second remappr_clink_ops backend beside nb_uart_ops
/*
 * Remappr node-bus — the ESB peer cluster-link transport (device model §8.4, D6).
 *
 * The node bus's COBS byte stream rides radio CTRL payloads: byte 0 is the tag
 * 0xE3 (0xE2 stays the RUCP relay), the rest up to 63 stream bytes. The first
 * chunk of every frame starts with a 0x00 delimiter, so a frame cut short by a
 * lost chunk ends there and costs only itself. The follower's chunks go up its
 * device link; the coordinator's down its mini-hub. Received chunks land in
 * rx_rb like UART bytes.
 *
 * Presence is the radio link (the device link LINKED, or the member's session
 * up on the mini-hub). The radio role follows the port direction, with the
 * both-coordinators tie-break of remappr_peer_esb_want_role().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/ring_buffer.h>

#include <remappr/peer_esb.h>
#include <remappr/radio.h>
#include <remappr/radio_phy.h>
#include <remappr/radio_proto.h>
#include <remappr/wire_constants.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* An auto port is the node's only port, so there is at most one esb-peer port. */
static struct nb_port *esb_port;
static uint32_t unlinked_since_ms;
static bool member;      /* the bond names this half as the member */
static bool was_linked;

static bool esb_linked(void)
{
	switch (remappr_phy_get_role()) {
	case REMAPPR_PHY_ROLE_DEV:
		return remappr_radio_ready();
	case REMAPPR_PHY_ROLE_HUB:
		return remappr_peer_hub_linked();
	default:
		return false;
	}
}

/* Radio service thread (follower) or mini-hub thread (coordinator). */
static void esb_rx(const uint8_t *frame, size_t len)
{
	struct nb_port *p = esb_port;

	if (p == NULL || len < 2U || frame[0] != REMAPPR_WIRE_PEER_PIPE_TAG) {
		return; /* a peer link carries no relay (0xE2) traffic */
	}
	uint32_t put = ring_buf_put(&p->rx_rb, &frame[1], (uint32_t)(len - 1U));

	p->rx_drops += (uint32_t)(len - 1U) - put;
	k_sem_give(&nb_wake);
}

static int esb_send(const uint8_t *chunk, size_t len)
{
	return (remappr_phy_get_role() == REMAPPR_PHY_ROLE_HUB)
		       ? remappr_peer_hub_send_ctrl(chunk, len)
		       : remappr_radio_send_ctrl_reply(chunk, len);
}

/* Hands every chunk over at once, so the frame has left when this returns. A
 * chunk the radio cannot take drops the rest of the frame: the CRC above drops
 * the frame and the node bus repeats what must arrive, as on a noisy UART. */
static int esb_tx_start(struct nb_port *p, size_t len)
{
	uint8_t c[REMAPPR_RADIO_CTRL_MAX] = {REMAPPR_WIRE_PEER_PIPE_TAG, 0x00};
	size_t head = 2U;
	size_t off = 0U;
	int err = esb_linked() ? 0 : -ENOTCONN;

	while (off < len && err == 0) {
		size_t n = MIN(len - off, sizeof(c) - head);

		memcpy(&c[head], &p->tx_active[off], n);
		err = esb_send(c, head + n);
		off += n;
		head = 1U;
	}
	if (err != 0) {
		LOG_DBG("%s: frame dropped (%d)", p->name, err);
	}
	K_SPINLOCK(&p->tx_lock) {
		p->tx_busy = false;
	}
	return 0;
}

static int esb_rx_start(struct nb_port *p)
{
	esb_port = p;
	member = remappr_peer_bond_is_member();
	unlinked_since_ms = k_uptime_get_32();
	remappr_radio_set_ctrl_rx_cb(esb_rx);
	remappr_peer_hub_set_ctrl_cb(esb_rx);
	return 0;
}

static void esb_rx_stop(struct nb_port *p)
{
	ARG_UNUSED(p);
	remappr_radio_set_ctrl_rx_cb(NULL);
	remappr_peer_hub_set_ctrl_cb(NULL);
	esb_port = NULL;
}

static bool esb_present(struct nb_port *p)
{
	ARG_UNUSED(p);
	return esb_linked();
}

/* Node-bus thread: give the radio the role the port's direction wants. */
static void esb_service(struct nb_port *p, uint32_t now)
{
	const bool linked = esb_linked();
	const enum remappr_phy_role cur = remappr_phy_get_role();
	enum remappr_phy_role want;

	if (linked && !was_linked) {
		member = remappr_peer_bond_is_member(); /* a pairing may have changed it */
	}
	if (linked || p->dir == NB_UPSTREAM) {
		unlinked_since_ms = now;
	}
	was_linked = linked;
	want = remappr_peer_esb_want_role(p->dir == NB_DOWNSTREAM, member, linked, cur,
					  now - unlinked_since_ms,
					  CONFIG_REMAPPR_CLUSTER_ESB_PEER_YIELD_MS);
	if (want != cur && remappr_peer_esb_set_role(want) != 0) {
		LOG_WRN("%s: radio role %d not taken", p->name, want);
	}
}

const struct remappr_clink_ops nb_esb_ops = {
	.tx_start = esb_tx_start,
	.rx_start = esb_rx_start,
	.rx_stop = esb_rx_stop,
	.present = esb_present,
	.service = esb_service,
};
