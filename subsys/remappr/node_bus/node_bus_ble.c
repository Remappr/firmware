// Pattern check: Strategy (Tier 1) — extended — a third remappr_clink_ops backend beside nb_uart_ops and nb_esb_ops
/*
 * Remappr node-bus — the BLE peer cluster-link transport (device model §8.5,
 * D6 BLE part 3).
 *
 * The node bus's COBS byte stream rides the peer GATT service: the follower
 * (peripheral) notifies, the coordinator (central) writes without response,
 * in chunks of up to ATT MTU − 3 bytes. BLE orders and acknowledges every
 * packet, so there is no tag byte and no sequence number. Each frame starts
 * with a 0x00 delimiter, so after a link drop the stream resyncs at the next
 * frame. Received chunks land in rx_rb like UART bytes; inputs are the
 * ordinary node-bus SUBMIT edges, and TIME_SYNC runs over the pipe as on a
 * wire.
 *
 * Presence is the peer glue's ready (linked, encrypted, the pipe open both
 * ways). The glue owns the link's roles; this port tells it the election once
 * it has settled over the link, as the ESB peer does.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/ring_buffer.h>

#include <remappr/peer_ble.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* An auto port is the node's only port, so there is at most one ble-peer port. */
static struct nb_port *ble_port;

/* Bluetooth RX thread. */
static void ble_rx(const uint8_t *data, size_t len)
{
	struct nb_port *p = ble_port;

	if (p == NULL) {
		return;
	}
	uint32_t put = ring_buf_put(&p->rx_rb, data, (uint32_t)len);

	p->rx_drops += (uint32_t)len - put;
	k_sem_give(&nb_wake);
}

/* Hands every chunk over at once, so the frame has left when this returns. A
 * chunk the stack cannot take drops the rest of the frame: the CRC above drops
 * the frame and the node bus repeats what must arrive, as on a noisy UART. */
static int ble_tx_start(struct nb_port *p, size_t len)
{
	uint8_t c[REMAPPR_PEER_BLE_CHUNK_BUF];
	const size_t max = MIN(remappr_peer_ble_chunk_max(), sizeof(c));
	size_t head = 1U; /* the frame's leading 0x00 */
	size_t off = 0U;
	int err = (remappr_peer_ble_ready() && max > head) ? 0 : -ENOTCONN;

	c[0] = 0x00;
	while (off < len && err == 0) {
		const size_t n = MIN(len - off, max - head);

		memcpy(&c[head], &p->tx_active[off], n);
		err = remappr_peer_ble_send(c, head + n);
		off += n;
		head = 0U;
	}
	if (err != 0) {
		LOG_DBG("%s: frame dropped (%d)", p->name, err);
	}
	K_SPINLOCK(&p->tx_lock) {
		p->tx_busy = false;
	}
	return 0;
}

static int ble_rx_start(struct nb_port *p)
{
	ble_port = p;
	remappr_peer_ble_set_rx(ble_rx);
	return 0;
}

static void ble_rx_stop(struct nb_port *p)
{
	ARG_UNUSED(p);
	remappr_peer_ble_set_rx(NULL);
	ble_port = NULL;
}

static bool ble_present(struct nb_port *p)
{
	ARG_UNUSED(p);
	return remappr_peer_ble_ready();
}

/* Node-bus thread: the election as this port sees it. It is settled once our
 * coordinator admitted us, or we granted a short-id to a member whose
 * heartbeat says it follows (not a stale main that faces us too); until then
 * the link's roles stand. */
static void ble_service(struct nb_port *p, uint32_t now)
{
	ARG_UNUSED(now);
	const bool settled = (p->dir == NB_UPSTREAM)
				     ? p->child == NB_CHILD_READY
				     : p->join.state >= REMAPPR_JOIN_TIME_SYNC &&
					       p->join.state <= REMAPPR_JOIN_READY &&
					       p->peer_status_seen && p->peer_role == 0U;

	remappr_peer_ble_election(settled, p->dir == NB_DOWNSTREAM);
}

const struct remappr_clink_ops nb_ble_ops = {
	.tx_start = ble_tx_start,
	.rx_start = ble_rx_start,
	.rx_stop = ble_rx_stop,
	.present = ble_present,
	.service = ble_service,
};
