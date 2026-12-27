// Pattern check: no GoF pattern (-) — rejected — the keyboard control dispatch moved here unchanged so every node image shares it
/*
 * Remappr device runtime — control transports and control auth (see
 * remappr/device_runtime.h). One dispatch path for every node image: the USB
 * and BLE control interfaces and the dongle relay (RUCP §6) feed the image's
 * control core; with CONFIG_REMAPPR_CONTROL_AUTH the one §19 session is shared
 * by all of them and guarded per transport.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/control.h>
#include <remappr/control_frag.h>
#include <remappr/device_runtime.h>
#if defined(CONFIG_REMAPPR_CLUSTER_RELAY)
#include <remappr/cluster.h>
#endif
#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
#include <remappr/control_auth.h> /* §19 session, bond store, rebind window */
#endif
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h>
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
#include <remappr/ble_control.h>
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h> /* relayed control: poll + reply over the 2.4 GHz link (§6) */
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h> /* BUSY heartbeat flag across a dispatch */
#endif

LOG_MODULE_DECLARE(remappr_devrt, CONFIG_REMAPPR_DEVICE_RUNTIME_LOG_LEVEL);

/* One frame cap serves every transport (USB report = BLE frame = 64 B). */
#define FRAME_CAP 64

/* Assembly buffer for a universal (0xE2) reply before §9.2 fragmentation: a
 * GET_MANIFEST, a GET_PERSONALITY_MAP or a plaintext GET_KEY_LAYOUT can exceed
 * one frame, so the core builds the whole reply here and
 * remappr_control_frag_send() splits it into FRAME_CAP frames. Legacy and
 * sealed replies are kept to one frame.
 *
 * Sized for the longest manifest, every namespace and verb built in: 455 B
 * (test_fullest_manifest fails when a new verb outgrows it). That is
 * (456-9)/(64-9) = 9 frames, which the radio reply FIFO holds: one in flight
 * plus REMAPPR_LINK_CTRL_FIFO_DEPTH (16). Through the dongle and then a cluster
 * member each frame but the short last one travels as two, 17 in all, so this
 * is also close to the most one reply may be (489 B). A reply with more to say
 * is paged by the host (GET_KEY_LAYOUT start += count). */
#define DISPATCH_CAP 456

static struct remappr_control *control;

#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
/* One auth session shared by every control transport (§19). */
static struct remappr_control_auth control_auth;

/* Transport-agnostic owner of the live auth session. Because the session is one
 * global struct, a handshake (BEGIN/FINISH) arriving on one transport must not
 * tear down a session another transport established. Each transport has a
 * distinct token (the address of its tag); while a session is active only its
 * owner may drive a new handshake. NULL = no owner (session idle), so any
 * transport may claim it. The relay has one token for all host-via-dongle
 * traffic (§6.4): a node reached through the dongle sees exactly one session,
 * since per-(origin,target) token minting belongs on the DONGLE — the node IS
 * the single endpoint here. */
static const char owner_tag[REMAPPR_DEVICE_RUNTIME_TRANSPORTS];
static const void *session_owner;
#endif

#if defined(CONFIG_REMAPPR_CONTROL_AUTH_SVC)
/* FINISH bond policy over the §19 trust set (multi-bond). A host already in
 * the set is accepted (ENFORCE against its own key); a presence-authorized bind
 * window, or a factory-fresh device with no bonds, allows a TOFU bind (added to
 * the set); an unknown host outside a window — or an unreadable bond store — is
 * refused. FAILS CLOSED: never downgrade a bonded device to accept-any-host. */
static enum remappr_control_bond_verdict bond_policy(void *ctx, const uint8_t presented[32],
						     uint8_t out[32])
{
	ARG_UNUSED(ctx);

	int rc = remappr_control_auth_bond_match(presented);

	if (rc == 1) {
		/* Member of the trust set: pin FINISH to exactly this key. */
		memcpy(out, presented, 32);
		return REMAPPR_CONTROL_BOND_ENFORCE;
	}
	if (rc == 0) {
		return REMAPPR_CONTROL_BOND_TOFU; /* factory-fresh: bind first host */
	}
	if (rc == -ENOENT && remappr_control_bind_active()) {
		return REMAPPR_CONTROL_BOND_TOFU; /* presence bind: add this host */
	}
	return REMAPPR_CONTROL_BOND_DENY; /* unknown host / unreadable store */
}

static void on_bound(void *ctx, const uint8_t peer[32])
{
	ARG_UNUSED(ctx);
	/* A TOFU bind spends the presence window regardless of whether the store
	 * succeeds — otherwise a flaky write would leave the window open for a
	 * second bind (one added host per window). A no-op on the factory path. */
	remappr_control_bind_consumed();
	if (remappr_control_auth_bond_add(peer) == 0) {
		LOG_INF("Control host bonded (added to trust set)");
		return;
	}
	/* The bond did not persist. Do NOT keep an established-but-unpersisted
	 * session: after a reboot bond_match() would miss this host and the
	 * next FINISH would be refused anyway — worse, on an empty store the
	 * device would TOFU-bind the next host (silent accept-any-host). Fail
	 * closed by dropping the session so the host must re-FINISH once the
	 * store works — the invariant "a bonded session has a persisted bond"
	 * holds across reboots. */
	LOG_ERR("Control bond store failed; rejecting session (fail closed)");
	remappr_control_auth_reset(&control_auth);
}

static const struct remappr_control_auth_hooks auth_hooks = {
	.bond_policy = bond_policy,
	.on_bound = on_bound,
	.ctx = NULL,
};
#endif /* CONFIG_REMAPPR_CONTROL_AUTH_SVC */

void remappr_device_runtime_control_attach(struct remappr_control *c, bool presence)
{
	control = c;
#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
	remappr_control_auth_reset(&control_auth);
	remappr_control_set_auth(c, &control_auth);
#endif
#if defined(CONFIG_REMAPPR_CONTROL_AUTH_SVC)
	remappr_control_set_auth_hooks(c, &auth_hooks);
	/* Open the §19 rebind window on physical presence at power-on, before the
	 * first poll. Without a presence source rebind is disabled (a
	 * factory-fresh device still TOFU-binds the first host). */
	remappr_control_bind_bootstrap(presence);
#else
	ARG_UNUSED(presence);
#endif
}

/* A universal (RUCP) frame: the router peels the UCH and self-frames the reply
 * (0xE2[+0xE1] prefix included). @p from picks the entry: a frame off the radio relay
 * leg (app -> dongle -> node): it may carry a plaintext outer-UCH target_node
 * != 0 because the dongle routed it here on our short-id over the authenticated
 * radio session, so the relay leg authenticates the target (N2b). Direct
 * USB/BLE frames stay strict.
 * A frame off the cluster relay (§7.3) takes the relayed entry too: its writes
 * follow this node's own auth setting, as on its USB (ruling 2026-12-16). */
static size_t dispatch_universal(const uint8_t *req, size_t n, uint8_t *resp, size_t cap,
				 enum remappr_device_runtime_transport from)
{
	if (from == REMAPPR_DEVICE_RUNTIME_CLUSTER) {
#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
		return remappr_control_dispatch_universal_relayed(control, req, n, resp, cap);
#else
		return 0; /* no cluster relay in this image: nothing may come from it */
#endif
	}
	return (from == REMAPPR_DEVICE_RUNTIME_RELAY)
		       ? remappr_control_dispatch_universal_relayed(control, req, n, resp, cap)
		       : remappr_control_dispatch_universal(control, req, n, resp, cap);
}

#if defined(CONFIG_REMAPPR_CONTROL_AUTH)

/* The sealed envelope follows the tag. dispatch_sealed returns either a real
 * sealed reply (>= envelope overhead) or, on an open failure, a short
 * PLAINTEXT ERR_AUTH. Tag only the former so a host never mistakes the
 * un-sealable error frame for a (mal-sized) envelope; the plaintext error goes
 * back as-is (byte 0 == 0, distinct from any opcode/tag). */
static size_t dispatch_sealed(const uint8_t *req, size_t n, uint8_t *resp)
{
	size_t s = remappr_control_dispatch_sealed(control, req + 1, n - 1U, resp + 1,
						   FRAME_CAP - 1);

	if (s >= REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD) {
		resp[0] = REMAPPR_CONTROL_SEALED_TAG;
		return s + 1U;
	}
	if (s > 0U) {
		memmove(resp, resp + 1, s); /* untagged plaintext ERR_AUTH */
	}
	return s;
}

/* Dispatch with the session-owner guard. A handshake (BEGIN/FINISH) from a
 * foreign transport may not tear down a session another transport owns: the
 * session is one global struct, and a BEGIN resets it unconditionally. Refuse
 * with ERR_AUTH while a session is active and owned by someone else; a foreign
 * sealed/read frame cannot claim ownership (only a handshake does) and a
 * foreign sealed frame fails to open anyway (it lacks the session key).
 * @p from also says whether the frame came off the relay leg: said by the
 * caller per transport, never inferred from the frame.
 *
 * A relayed handshake (§6) arrives universal-wrapped ([0xE2][UCH][0x60/0x61…]),
 * so the guard peeks INSIDE the UCH, not just at req[0] — the pure predicate
 * recognises both framings (and excludes the sealed forms). */
static size_t dispatch(const uint8_t *req, size_t n, uint8_t *resp,
		       enum remappr_device_runtime_transport from)
{
	const void *owner_token = &owner_tag[from];
	const bool is_handshake = remappr_ctrl_frame_is_handshake(req, n);
	size_t rlen;

	control->link_busy = remappr_device_runtime_link_busy(from);
	if (remappr_ctrl_owner_guard_blocks(session_owner, owner_token,
					    remappr_control_auth_active(&control_auth),
					    is_handshake)) {
		resp[0] = req[0];
		resp[1] = (n >= 2U) ? req[1] : 0U;
		resp[2] = REMAPPR_CTRL_ERR_AUTH;
		resp[3] = 0;
		resp[4] = 0;
		resp[5] = 0;
		return REMAPPR_CONTROL_RESP_HDR_LEN;
	}

	if (req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG) {
		rlen = dispatch_universal(req, n, resp, DISPATCH_CAP, from);
	} else if (from == REMAPPR_DEVICE_RUNTIME_CLUSTER) {
		rlen = 0; /* the cluster relay carries universal frames only */
	} else if (req[0] == REMAPPR_CONTROL_SEALED_TAG) {
		rlen = dispatch_sealed(req, n, resp);
	} else {
		/* Plaintext: reads + handshake pass, mutating verbs report ERR_AUTH. */
		rlen = remappr_control_dispatch_gated(control, req, n, resp, FRAME_CAP);
	}

	/* Resync the session owner: a handshake that ran claims the session for its
	 * transport; any path that left the session inactive (IDLE/FAILED) releases
	 * it so another transport may claim. A foreign read/sealed frame never
	 * claims — only a handshake does. */
	session_owner = remappr_ctrl_owner_after_dispatch(
		session_owner, owner_token, remappr_control_auth_active(&control_auth),
		is_handshake);
	return rlen;
}

bool remappr_device_runtime_link_busy(enum remappr_device_runtime_transport from)
{
	return from < REMAPPR_DEVICE_RUNTIME_TRANSPORTS &&
	       remappr_ctrl_owner_guard_blocks(session_owner, &owner_tag[from],
					       remappr_control_auth_active(&control_auth), true);
}

#else /* !CONFIG_REMAPPR_CONTROL_AUTH */

bool remappr_device_runtime_link_busy(enum remappr_device_runtime_transport from)
{
	(void)from;
	return false;
}

static size_t dispatch(const uint8_t *req, size_t n, uint8_t *resp,
		       enum remappr_device_runtime_transport from)
{
	if (req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG) {
		return dispatch_universal(req, n, resp, DISPATCH_CAP, from);
	}
	if (from == REMAPPR_DEVICE_RUNTIME_CLUSTER) {
		return 0; /* the cluster relay carries universal frames only */
	}
	/* A legacy reply is one frame: the host never reassembles one. */
	return remappr_control_dispatch(control, req, n, resp, FRAME_CAP);
}

#endif /* CONFIG_REMAPPR_CONTROL_AUTH */

/* The request being served, for a verb that answers later. */
static const uint8_t *cur_req;
static size_t cur_len;
static remappr_device_runtime_send_fn cur_send;

bool remappr_device_runtime_current(const uint8_t **req, size_t *len,
				    remappr_device_runtime_send_fn *send)
{
	if (cur_req == NULL) {
		return false;
	}
	*req = cur_req;
	*len = cur_len;
	*send = cur_send;
	return true;
}

void remappr_device_runtime_control_serve(enum remappr_device_runtime_transport from,
					  const uint8_t *req, size_t len,
					  remappr_device_runtime_send_fn send)
{
	static uint8_t resp[DISPATCH_CAP];

	if (control == NULL || len == 0U || from >= REMAPPR_DEVICE_RUNTIME_TRANSPORTS) {
		return;
	}
#if defined(CONFIG_REMAPPR_NODE_BUS)
	/* §N5a: a request may erase/write a config slot (WRITE_CONFIG_BEGIN/CHUNK,
	 * COMMIT + activation) and stall this node for a while. Raise the BUSY
	 * heartbeat flag across the dispatch so a watcher extends its departure
	 * grace instead of failing over. Sealed frames cannot be classified before
	 * they are opened, so every dispatch is bracketed: the flag is a lock-free
	 * store, and a read sampled as BUSY only lengthens a grace window. */
	(void)remappr_node_bus_set_busy(true);
#endif
	cur_req = req;
	cur_len = len;
	cur_send = send;
	const size_t rlen = dispatch(req, len, resp, from);

	cur_req = NULL;
#if defined(CONFIG_REMAPPR_NODE_BUS)
	(void)remappr_node_bus_set_busy(false);
#endif

	if (rlen == 0U) {
		return;
	}
	/* One frame if it fits, else a §9.2 FRAG chain over @p send. Legacy and
	 * sealed replies are always single-frame (capped above), so only an
	 * oversized universal reply fragments. */
	int err = remappr_control_frag_send(resp, rlen, FRAME_CAP, send);

	if (err && err != -EAGAIN && err != -ENOTCONN) {
		LOG_WRN("Control response send failed (%d)", err);
	}
}

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
/* Send a control reply back to the app via the dongle (RUCP §6 reply leg). */
static int radio_send_reply(const uint8_t *resp, size_t len)
{
	return remappr_radio_send_ctrl_reply(resp, len);
}
#endif

void remappr_device_runtime_control_poll(void)
{
	uint8_t req[FRAME_CAP];
	int n = 0;

	if (control == NULL) {
		return;
	}

#if defined(CONFIG_REMAPPR_BLE_CONTROL) && defined(CONFIG_REMAPPR_CONTROL_AUTH)
	/* The BLE control owner dropped (see ble_control.c): reset the session it
	 * owned, here on the dispatch thread — resetting the PSA session in the BLE
	 * disconnect callback would race the open/seal/handshake calls below. Only
	 * reset if BLE actually OWNED the auth session: a BLE peer that merely held
	 * the transport slot (e.g. issued a read) must not tear down a USB-owned
	 * session. Done before any dispatch so a USB host can claim the freed session
	 * this same tick. */
	if (remappr_ble_control_take_pending_reset() &&
	    session_owner == &owner_tag[REMAPPR_DEVICE_RUNTIME_BLE]) {
		remappr_control_auth_reset(&control_auth);
		session_owner = NULL;
	}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Every queued request, not one per pass: the loop sleeps until the
	 * next wake, and one wake may stand for several requests. */
	while ((n = remappr_control_usb_poll(req, sizeof(req))) > 0) {
		remappr_device_runtime_control_serve(REMAPPR_DEVICE_RUNTIME_USB, req, (size_t)n,
						     remappr_control_usb_send);
	}
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	while ((n = remappr_ble_control_poll(req, sizeof(req))) > 0) {
		remappr_device_runtime_control_serve(REMAPPR_DEVICE_RUNTIME_BLE, req, (size_t)n,
						     remappr_ble_control_send);
	}
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* App->dongle->node relayed control (RUCP §6): the link core decrypted a
	 * CTRL frame off the radio session; dispatch it and seal the reply uplink.
	 * No outer-target rewrite: the relayed universal entry accepts the
	 * dongle-routed target_node (authenticated by the relay, N2b). */
	while ((n = remappr_radio_poll_ctrl(req, sizeof(req))) > 0) {
		remappr_device_runtime_control_serve(REMAPPR_DEVICE_RUNTIME_RELAY, req, (size_t)n,
						     radio_send_reply);
	}
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_RELAY)
	/* Frames a cluster member relayed to this node, and the replies to the
	 * ones this node relayed (§7.3). */
	remappr_cluster_relay_poll();
#endif
	ARG_UNUSED(req);
	ARG_UNUSED(n);
}
