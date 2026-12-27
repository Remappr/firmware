// pattern-check: skip — one pending slot + a queue drained on the dispatch thread, like the dongle's pending table.
/*
 * Cluster relay (docs/plans/universal-device-model.md §7.3).
 *
 * Attached side: the app sends CLUSTER.RELAY with a whole 0xE2 frame for a
 * member. This node broadcasts it as REMAPPR_PKT_RUCP_RELAY (the member is named
 * in the payload; node-bus unicast cannot reach a follower's granted short-id),
 * keeps one pending entry and answers on the request's own path when the
 * member's reply comes back, one CLUSTER.RELAY reply per member reply frame, or
 * ERR_STATE after REMAPPR_CLUSTER_RELAY_TIMEOUT_MS. Through the dongle the same
 * request arrives nested in the dongle relay (§7.4) and goes back the same way.
 *
 * Member side: a frame relayed to this node is served as
 * REMAPPR_DEVICE_RUNTIME_CLUSTER (writes follow its own auth setting) and each reply
 * frame goes back to its origin.
 *
 * The node_bus thread only queues; everything else runs on the dispatch thread.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include <remappr/app_loop.h>
#include <remappr/cluster.h>
#include <remappr/cluster_ns.h>
#include <remappr/control.h>
#include <remappr/control_frag.h>
#include <remappr/device_runtime.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>

#include "cluster_relay.h"

LOG_MODULE_DECLARE(remappr_cluster, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

#define FRAME_MAX REMAPPR_RUCP_RELAY_FRAME_MAX
/* An outer CLUSTER.RELAY reply: tag + UCH + response header + one member frame. */
#define OUTER_MAX (1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN + FRAME_MAX)

struct relay_msg {
	uint16_t peer;
	uint8_t  kind;
	uint8_t  len;
	uint8_t  frame[FRAME_MAX];
};

K_MSGQ_DEFINE(relay_q, sizeof(struct relay_msg), CONFIG_REMAPPR_CLUSTER_RELAY_QUEUE, 2);

/* The one outstanding relay this node made for its host (dispatch thread). */
static struct {
	bool active;
	uint16_t target;
	uint8_t inner_rid;
	uint8_t uch[REMAPPR_UCH_LEN]; /* the host request's UCH */
	uint8_t cmd;
	uint8_t seq;
	remappr_device_runtime_send_fn send;
	int64_t deadline;
} pend;

static uint16_t serve_origin; /* member side: who the reply goes to */
static bool registered;

static void deadline_cb(struct k_timer *t)
{
	ARG_UNUSED(t);
	remappr_app_loop_wake(); /* the poll answers the timeout */
}

static K_TIMER_DEFINE(relay_timer, deadline_cb, NULL);

/* node_bus thread: keep a relay meant for this node; the poll serves it. */
static void relay_rx(const struct remappr_ctrl_header *h, const uint8_t *payload, void *user)
{
	struct remappr_rucp_relay r;
	struct relay_msg m;

	ARG_UNUSED(user);
	if (payload == NULL || remappr_rucp_relay_decode(payload, h->len, &r) != REMAPPR_NP_OK ||
	    r.target != remappr_node_bus_my_short_id() || r.origin == r.target) {
		return;
	}
	m.peer = r.origin;
	m.kind = r.kind;
	m.len = r.frame_len;
	memcpy(m.frame, r.frame, r.frame_len);
	if (k_msgq_put(&relay_q, &m, K_NO_WAIT) != 0) {
		LOG_WRN("relay queue full: frame from %u dropped", r.origin);
		return; /* the requester times out */
	}
	remappr_app_loop_wake();
}

static int relay_send(uint16_t target, uint8_t kind, const uint8_t *frame, size_t len)
{
	uint8_t payload[REMAPPR_RUCP_RELAY_HDR_LEN + FRAME_MAX];
	const struct remappr_rucp_relay r = {
		.target = target,
		.origin = remappr_node_bus_my_short_id(),
		.kind = kind,
		.frame = frame,
		.frame_len = (uint8_t)MIN(len, (size_t)FRAME_MAX),
	};
	int n;

	if (len > FRAME_MAX) {
		return -EMSGSIZE;
	}
	n = remappr_rucp_relay_encode(&r, payload, sizeof(payload));
	if (n < 0) {
		return -EINVAL;
	}
	return remappr_node_bus_broadcast_control(REMAPPR_PKT_RUCP_RELAY, payload, (uint16_t)n);
}

/* How long a reply frame waits for a TX slot, in ms. */
#define MEMBER_SEND_WAIT_MS 50

/* Member side: each frame of this node's reply goes back to its origin. This
 * thread outranks the node-bus thread, so a long chain fills the TX queue
 * before anything leaves: wait for a slot rather than lose a frame. */
static int member_send(const uint8_t *frame, size_t len)
{
	for (int i = 0; i < MEMBER_SEND_WAIT_MS && !remappr_node_bus_tx_room(); i++) {
		k_msleep(1);
	}
	return relay_send(serve_origin, REMAPPR_RUCP_RELAY_REPLY, frame, len);
}

/* Attached side: one CLUSTER.RELAY reply to the host, on its own path. */
static void host_reply(uint8_t status, const uint8_t *frame, size_t len)
{
	uint8_t out[OUTER_MAX];
	uint8_t *r = &out[1 + REMAPPR_UCH_LEN];

	out[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	out[1] = REMAPPR_UCH_VERSION;
	out[2] = REMAPPR_NS_CLUSTER;
	out[3] = REMAPPR_UCH_FLAG_RESP;
	out[4] = pend.uch[3]; /* the host's request_id */
	sys_put_le16(0, &out[5]);
	sys_put_le16(0, &out[7]);
	r[0] = pend.cmd;
	r[1] = pend.seq;
	r[2] = status;
	r[3] = 0;
	sys_put_le16((uint16_t)len, &r[4]);
	memcpy(&r[REMAPPR_CONTROL_RESP_HDR_LEN], frame, len);

	int err = remappr_control_frag_send(out, 1U + REMAPPR_UCH_LEN +
					    REMAPPR_CONTROL_RESP_HDR_LEN + len,
					    REMAPPR_CONTROL_FRAME_CAP, pend.send);

	if (err && err != -EAGAIN && err != -ENOTCONN) {
		LOG_WRN("relay reply send failed (%d)", err);
	}
}

int remappr_cluster_relay_op(void *user, const uint8_t *frame, size_t len)
{
	const uint8_t *req;
	size_t req_len;
	remappr_device_runtime_send_fn send;

	ARG_UNUSED(user);
	if (len < 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_REQ_HDR_LEN || len > FRAME_MAX ||
	    frame[0] != REMAPPR_CONTROL_UNIVERSAL_TAG) {
		return -EINVAL;
	}
	const uint16_t target = sys_get_le16(&frame[5]);

	if (target == 0U || target == remappr_node_bus_my_short_id()) {
		return -EINVAL; /* a member, not this node */
	}
	/* The answer goes back later on the host request's own (plaintext) path. */
	if (!remappr_device_runtime_current(&req, &req_len, &send) ||
	    req_len < 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_REQ_HDR_LEN ||
	    req[0] != REMAPPR_CONTROL_UNIVERSAL_TAG || req[1] != REMAPPR_UCH_VERSION) {
		return -EINVAL;
	}
	if (pend.active) {
		return -EBUSY;
	}
	if (relay_send(target, REMAPPR_RUCP_RELAY_REQ, frame, len) != 0) {
		return -EIO;
	}
	pend.active = true;
	pend.target = target;
	pend.inner_rid = frame[4];
	memcpy(pend.uch, &req[1], REMAPPR_UCH_LEN);
	pend.cmd = req[1 + REMAPPR_UCH_LEN];
	pend.seq = req[2 + REMAPPR_UCH_LEN];
	pend.send = send;
	pend.deadline = k_uptime_get() + REMAPPR_CLUSTER_RELAY_TIMEOUT_MS;
	k_timer_start(&relay_timer, K_MSEC(REMAPPR_CLUSTER_RELAY_TIMEOUT_MS + 1U), K_NO_WAIT);
	return 0;
}

/* A member's reply frame: hand it to the host; stay open while it fragments. */
static void on_reply(const struct relay_msg *m)
{
	if (!pend.active || m->peer != pend.target ||
	    m->len < 1U + REMAPPR_UCH_LEN || m->frame[4] != pend.inner_rid) {
		return; /* late, foreign or for a relay already answered */
	}
	host_reply(REMAPPR_CTRL_OK, m->frame, m->len);
	if ((m->frame[3] & REMAPPR_UCH_FLAG_FRAG_MORE) != 0U) {
		pend.deadline = k_uptime_get() + REMAPPR_CLUSTER_RELAY_TIMEOUT_MS;
		k_timer_start(&relay_timer, K_MSEC(REMAPPR_CLUSTER_RELAY_TIMEOUT_MS + 1U),
			      K_NO_WAIT);
		return;
	}
	pend.active = false;
	k_timer_stop(&relay_timer);
}

void remappr_cluster_relay_poll(void)
{
	struct relay_msg m;

	if (!registered) {
		registered = remappr_node_bus_add_control_handler(REMAPPR_PKT_RUCP_RELAY,
								  relay_rx, NULL) == 0;
	}
	while (k_msgq_get(&relay_q, &m, K_NO_WAIT) == 0) {
		if (m.kind == REMAPPR_RUCP_RELAY_REPLY) {
			on_reply(&m);
			continue;
		}
		serve_origin = m.peer;
		remappr_device_runtime_control_serve(REMAPPR_DEVICE_RUNTIME_CLUSTER, m.frame,
						     m.len, member_send);
	}
	if (pend.active && k_uptime_get() >= pend.deadline) {
		LOG_WRN("relay to %u timed out", pend.target);
		pend.active = false;
		host_reply(REMAPPR_CTRL_ERR_STATE, NULL, 0);
	}
}
