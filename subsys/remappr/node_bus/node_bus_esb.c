// Pattern check: Strategy (Tier 1) — extended — a second remappr_clink_ops backend beside nb_uart_ops
/*
 * Remappr node-bus — the ESB peer cluster-link transport (device model §8.4, D6).
 *
 * The node bus's COBS byte stream rides radio CTRL payloads: byte 0 is the tag
 * 0xE3 (0xE2 stays the RUCP relay), the rest up to 62 stream bytes. The first
 * chunk of every frame starts with a 0x00 delimiter, so a frame cut short by a
 * lost chunk ends there and costs only itself. The follower's chunks go up its
 * device link; the coordinator's down its mini-hub. Received chunks land in
 * rx_rb like UART bytes.
 *
 * Presence is the radio link (the device link LINKED, or the member's session
 * up on the mini-hub). The radio role follows the port direction, with the
 * both-coordinators tie-break of remappr_peer_esb_want_role().
 *
 * The member's input rides native radio input packets, not this pipe (part 4):
 * the mini-hub turns them into input events (peer_input.c) and queues them
 * here; the node-bus thread takes them in through nb_handle_input as if read
 * off the port, so press tracking and the release on departure hold.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
/* Hub silence that turns the radio role: 2.5 keepalives (40 ms) of no frame. */
#define ESB_ROLE_SILENT_US 100000U
static struct nb_port *esb_port;

/* The member's input events, mini-hub thread -> node-bus thread. Deep enough for
 * one packet's worth of edges (a chord, a fast mouse sweep) between passes. */
K_MSGQ_DEFINE(esb_in_q, sizeof(struct remappr_input_event), CONFIG_REMAPPR_CLUSTER_ESB_PEER_INPUT_Q, 4);
static uint32_t unlinked_since_ms;
static enum remappr_peer_bond_side bond_side;
static bool was_linked;
static bool linked_once; /* the link was up since the port started */
static bool hub_at_loss; /* the radio ran the hub when the link last dropped */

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

/* How long a chunk waits for room in the radio's queue, in ms. */
#define ESB_SEND_WAIT_MS 20

/* A relayed reply chain (§7.3) is more chunks than the queue holds: wait for
 * room, the radio drains it from a higher-priority thread. */
static int esb_send(const uint8_t *chunk, size_t len)
{
	int err;

	for (int i = 0;; i++) {
		err = (remappr_phy_get_role() == REMAPPR_PHY_ROLE_HUB)
			      ? remappr_peer_hub_send_ctrl(chunk, len)
			      : remappr_radio_send_ctrl_reply(chunk, len);
		if (err != -EAGAIN || i == ESB_SEND_WAIT_MS) {
			return err;
		}
		k_msleep(1);
	}
}

/* Hands every chunk over, so the frame has left when this returns. A
 * chunk the radio cannot take drops the rest of the frame: the CRC above drops
 * the frame and the node bus repeats what must arrive, as on a noisy UART. */
/* A sealed chunk must fit an ACK payload with the container's flags byte
 * (REMAPPR_PLINK_FRAME_MAX), so a chunk is one byte short of a CTRL frame. */
#define ESB_CHUNK_MAX (REMAPPR_RADIO_CTRL_MAX - 1U)

static int esb_tx_start(struct nb_port *p, size_t len)
{
	uint8_t c[ESB_CHUNK_MAX] = {REMAPPR_WIRE_PEER_PIPE_TAG, 0x00};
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
	bond_side = remappr_peer_bond_side();
	linked_once = false;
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

/* An older POLL echo no longer speaks for the link (2.5 keepalives of 40 ms). */
#define ESB_BEACON_FRESH_US 100000U

bool nb_esb_time_sample(uint32_t now, struct remappr_sync_sample *s)
{
	uint32_t epoch;
	uint32_t at;

	if (remappr_radio_beacon_time(&epoch, &at) != 0 || now - at > ESB_BEACON_FRESH_US) {
		return false;
	}
	/* shortcut: the epoch is stamped before the hub's TX and the arrival after
	 * the air and the radio ISR, so this clock reads a fixed ~0.1-0.3 ms behind
	 * the coordinator's; subtract a measured constant if HIL shows it matters. */
	*s = (struct remappr_sync_sample){.offset_us = (int32_t)(epoch - at), .at_us = at};
	return true;
}

uint16_t remappr_node_bus_esb_member(void)
{
	const struct nb_port *p = esb_port;

	if (p == NULL || p->dir != NB_DOWNSTREAM || !p->ready) {
		return 0U;
	}
	return p->join.short_id;
}

int remappr_node_bus_esb_input(const struct remappr_input_event *ev)
{
	if (k_msgq_put(&esb_in_q, ev, K_NO_WAIT) != 0) {
		return -EAGAIN;
	}
	k_sem_give(&nb_wake);
	return 0;
}

/* Node-bus thread: the member's queued input, as if it had arrived on the port.
 * Its source is the id this port granted, whatever the event says. */
static void esb_take_input(struct nb_port *p)
{
	struct remappr_input_event ev;

	while (k_msgq_get(&esb_in_q, &ev, K_NO_WAIT) == 0) {
		if (p->dir != NB_DOWNSTREAM) {
			continue; /* the role turned: it belongs to no member now */
		}
		ev.src = (uint8_t)p->join.short_id;
		nb_handle_input(p, &ev);
	}
}

/* No election has run since boot. It needs a link that holds, so a first link
 * that dropped decided nothing: the bond's hub must keep the hub role, or both
 * halves end up in the device role and never meet again. */
static bool esb_unelected(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	return remappr_election_state_get(&nb_elect) == REMAPPR_ELECT_IDLE;
#else
	return false;
#endif
}

/* Node-bus thread: give the radio the role the port's direction wants. */
static void esb_service(struct nb_port *p, uint32_t now)
{
	esb_take_input(p);

	const enum remappr_phy_role cur = remappr_phy_get_role();
	/* A hub whose member went quiet for a few keepalives counts as unlinked
	 * here, so a follower that ran the hub turns to the device as soon as its
	 * coordinator took the hub (the election misses its beacons in 300 ms). */
	const bool linked = (cur == REMAPPR_PHY_ROLE_HUB)
				    ? remappr_peer_hub_heard_within(ESB_ROLE_SILENT_US)
				    : esb_linked();
	enum remappr_phy_role want;

	if (linked && !was_linked) {
		bond_side = remappr_peer_bond_side(); /* a pairing may have changed it */
		linked_once = true;
	}
	if (!linked && was_linked) {
		hub_at_loss = cur == REMAPPR_PHY_ROLE_HUB;
	}
	if (linked || p->dir == NB_UPSTREAM) {
		unlinked_since_ms = now;
	}
	was_linked = linked;

	const struct remappr_peer_esb_state st = {
		.coordinator = p->dir == NB_DOWNSTREAM,
		.member = bond_side == REMAPPR_PEER_BOND_MEMBER,
		/* Before any election the bond's hub, or a half pairing as the
		 * hub, takes the hub role so the other half can find it. */
		.hub_first = remappr_peer_esb_pairing_hub() ||
			     (bond_side == REMAPPR_PEER_BOND_HUB &&
			      (!linked_once || esb_unelected())),
		.linked = linked,
		/* The election is settled: our coordinator admitted us, or we
		 * granted a short-id to a member whose heartbeat says it follows
		 * (not a stale main that faces us too). The coordinator sees it
		 * first (before the member's time sync), so it turns before the
		 * member does: a member that turned first would drop the link
		 * before its coordinator ever saw it join. */
		.joined = (p->dir == NB_UPSTREAM)
				  ? p->child == NB_CHILD_READY
				  : p->join.state >= REMAPPR_JOIN_TIME_SYNC &&
					    p->join.state <= REMAPPR_JOIN_READY &&
					    p->peer_status_seen && p->peer_role == 0U,
		.hub_at_loss = hub_at_loss,
	};

	want = remappr_peer_esb_want_role(&st, cur, now - unlinked_since_ms,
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
	.sealed = true, /* CTRL payloads are AES-CCM sealed under the pairing LTK */
};
