/*
 * Remappr dongle — RUCP §6 host<->node control relay.
 *
 * Split from dongle.c for navigability (see dongle_internal.h). This is the host
 * control plane: it serves DONGLE-namespace verbs locally (LIST_NODES /
 * GET_NODE_INFO, §5.9), injects host frames as sealed CTRL downlinks to a node
 * (§6.2 / §6.4 owner isolation), frames host replies (fragmenting oversized ones
 * via §9.2), and times out relayed requests a node never answered (§10). The hub
 * + downlink TX queue it drives are owned by the dongle.c loop and reached via
 * the internal header. Active only when CONFIG_REMAPPR_CONTROL_USB is set.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/logging/log.h>

#include "dongle_internal.h"

#if defined(CONFIG_REMAPPR_CONTROL_USB)

#include <string.h>

#include "bonds.h"            /* persisted-bond delete for the FORGET_NODE verb */
#include "usb.h"              /* NKRO routing preference for the SET_NKRO verb  */
#include <app_version.h>     /* APP_VERSION_* for the §7.2 self device-info */
#include <zephyr/kernel.h>

#include <remappr/function.h>
#include <remappr/dongle_hub.h>
#if defined(CONFIG_REMAPPR_CAPABILITIES_DT)
#include <remappr/board_caps.h>     /* hw_caps for the §7.2 self personality map */
#endif
#include <remappr/radio_proto.h>
#include <remappr/control.h>      /* RUCP UCH/status constants for the relay (§6/§10) */
#include <remappr/control_frag.h> /* §9.2 FRAG: split an oversized reply into frames */
#include <remappr/control_usb.h>  /* host control transport */
#if defined(CONFIG_REMAPPR_BOOTLOADER)
#include <remappr/bootloader.h>   /* ENTER_BOOTLOADER */
#endif
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
#include <remappr/config_blob.h>   /* REMAPPR_BLOB_READER_VERSION */
#include <remappr/device_config.h> /* the dongle's own config store (TBL_DONGLE) */
#endif

LOG_MODULE_DECLARE(remappr_dongle_hub, CONFIG_REMAPPR_DONGLE_LOG_LEVEL);

/* DONGLE-namespace verbs served locally (RUCP §5.9, target_node == 0). */
#define DONGLE_VERB_LIST_NODES       0x01
#define DONGLE_VERB_GET_NODE_INFO    0x02
#define DONGLE_VERB_OPEN_PAIR_WINDOW 0x03 /* arg[0]: 1 open (default) / 0 close  */
#define DONGLE_VERB_FORGET_NODE      0x04 /* arg: u16 short_id — unbond a node   */
#define DONGLE_VERB_CLEAR_ALL_BONDS  0x05 /* no arg — wipe the whole bond table  */
#define DONGLE_VERB_GET_MASTER       0x06 /* no arg — node record of the master  */
#define DONGLE_VERB_SET_NKRO         0x07 /* arg[0]: 1 NKRO / 0 boot 6KRO; no arg
					   * = query. Reply: u8 current state.   */
#define DONGLE_VERB_GET_LINK_STATS   0x08 /* no arg — §16 hop map + PER window  */
#define DONGLE_VERB_GET_PIPE_TABLE   0x09 /* no arg — raw pipe table (§5.9)     */
#define DONGLE_VERB_ENTER_BOOTLOADER 0x0A /* arg "DFU!" — reboot into the board's
					   * bootloader for an update            */
#define DONGLE_VERB_CHANGE_CHANNELS  0x0B /* arg: u8 mode [, u8 n, n channels] —
					   * plan a hop-map change, rolled out a
					   * slot at a time (§16)                */

#if defined(CONFIG_REMAPPR_BOOTLOADER)
/* ENTER_BOOTLOADER's confirmation argument: the dongle stops relaying until it
 * is reflashed or replugged, so a stray frame must not trigger it. */
static const uint8_t enter_bootloader_arg[] = {'D', 'F', 'U', '!'};
/* Time for the reply to leave over USB before the reboot. */
#define ENTER_BOOTLOADER_DELAY_MS 200U
#endif

/* Inner response area in one 64-byte host report: [0xE2][UCH:8][resp hdr:6][data]. */
#define HOST_DATA_CAP                                                          \
	(REMAPPR_CONTROL_USB_REPORT_LEN - (1 + REMAPPR_UCH_LEN +              \
					   REMAPPR_CONTROL_RESP_HDR_LEN))

/* Largest DONGLE-ns reply payload: a LIST_NODES record (§5.9) for every bondable
 * pipe. It overflows one 64-byte report past 3 nodes, so such a reply is emitted
 * as a FRAG chain (§9.2) rather than truncated; this bounds the assembly buffer. */
#define DONGLE_NS_DATA_CAP                                                      \
	((REMAPPR_RADIO_PIPE_LAST - REMAPPR_RADIO_PIPE_FIRST + 1) *           \
	 REMAPPR_DONGLE_NS_NODE_REC)

/* Frame + send a host reply: [0xE2][UCH RESP][inner: cmd|seq|status|0|dlen|data].
 * request_id 0xFF is fire-and-forget — suppress the reply (§4.2), matching the
 * node, so a host that sent one never sees a spurious response. */
static void host_send_reply(uint8_t ns, uint8_t request_id, uint16_t target_node,
			    uint8_t cmd, uint8_t seq, uint8_t status,
			    const uint8_t *data, uint16_t dlen)
{
	if (request_id == REMAPPR_HUB_REQUEST_ID_NONE) {
		return;
	}

	/* Build the complete [0xE2][UCH][inner] reply, then hand it to the §9.2
	 * fragmenter: it sends one frame when it fits and a FRAG chain when the
	 * payload (e.g. LIST_NODES for >3 nodes) overflows one 64-byte report. */
	uint8_t resp[1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN +
		     DONGLE_NS_DATA_CAP];
	const size_t off = 1U + REMAPPR_UCH_LEN; /* inner-frame start */

	if (dlen > DONGLE_NS_DATA_CAP) {
		dlen = 0;
		status = REMAPPR_CTRL_ERR_ARG; /* should not happen for DONGLE-ns */
	}

	resp[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	resp[1] = REMAPPR_UCH_VERSION;
	resp[2] = ns;
	resp[3] = REMAPPR_UCH_FLAG_RESP;
	resp[4] = request_id;
	resp[5] = (uint8_t)(target_node & 0xFF);
	resp[6] = (uint8_t)(target_node >> 8);
	resp[7] = 0;
	resp[8] = 0;
	resp[off + 0] = cmd;
	resp[off + 1] = seq;
	resp[off + 2] = status;
	resp[off + 3] = 0;
	resp[off + 4] = (uint8_t)(dlen & 0xFF);
	resp[off + 5] = (uint8_t)(dlen >> 8);
	if (dlen != 0U && data != NULL) {
		memcpy(&resp[off + REMAPPR_CONTROL_RESP_HDR_LEN], data, dlen);
	}
	(void)remappr_control_frag_send(
		resp, off + REMAPPR_CONTROL_RESP_HDR_LEN + dlen,
		REMAPPR_CONTROL_USB_REPORT_LEN, remappr_control_usb_send);
}

/* What the dongle reports about itself: firmware version, plus its config
 * store when the device-config service is built in. */
static void self_state(struct remappr_dongle_self *self)
{
	*self = (struct remappr_dongle_self){
		.fw_major = APP_VERSION_MAJOR,
		.fw_minor = APP_VERSION_MINOR,
		.fw_patch = APP_PATCHLEVEL,
		.function_bits = REMAPPR_FUNCTION_BITS, /* its composite HID device */
	};
	self->uid_len = (remappr_node_uid(self->uid) == 0) ? REMAPPR_NODE_UID_LEN : 0U;
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
	size_t cap = remappr_device_config_capacity();

	self->schema_version = REMAPPR_BLOB_READER_VERSION;
	self->has_active = remappr_device_config_active(&self->config_version);
	self->max_config_bytes = cap > 0xFFFFU ? 0xFFFFU : (uint16_t)cap;
#endif
#if defined(CONFIG_REMAPPR_BOOTLOADER)
	self->can_enter_bootloader = remappr_bootloader_available();
#endif
#if defined(CONFIG_REMAPPR_CAPABILITIES_DT)
	self->hw_caps = remappr_caps_runtime(); /* input-layout plan §1 */
#endif
}

/* Hand a COMMON verb other than discovery (the config verbs: WRITE / VALIDATE /
 * COMMIT / ROLLBACK, READ_CONFIG_CHUNK, …) to the device-config control core,
 * which frames its own reply. Without the service the dongle has no store and
 * answers ERR_CMD, matching a node that does not serve them. Not sealed: the
 * dongle holds no §19 session, so like OPEN_PAIR_WINDOW and FORGET_NODE these
 * are gated by local USB access. */
static void serve_common_config(const uint8_t *req, int n,
				const struct remappr_dongle_route_out *d,
				uint8_t cmd, uint8_t seq)
{
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
	uint8_t resp[REMAPPR_CONTROL_USB_REPORT_LEN * 4U];
	size_t rlen = remappr_device_config_dispatch(req, (size_t)n, resp,
						     sizeof(resp));

	if (rlen > 0U) {
		(void)remappr_control_frag_send(resp, rlen,
						REMAPPR_CONTROL_USB_REPORT_LEN,
						remappr_control_usb_send);
	}
	ARG_UNUSED(d);
	ARG_UNUSED(cmd);
	ARG_UNUSED(seq);
#else
	ARG_UNUSED(req);
	ARG_UNUSED(n);
	host_send_reply(d->ns, d->request_id, 0, cmd, seq, REMAPPR_CTRL_ERR_CMD,
			NULL, 0);
#endif
}

/* Serve a COMMON-namespace verb addressed to the dongle ITSELF (target_node ==
 * 0, §7.2). Discovery (device info, personality map, limits) identifies it as a
 * ROLE_DONGLE device so a host lands on the node roster; the records are built
 * by the pure hub library (remappr_dongle_self_*, unit-tested). Everything else
 * goes to serve_common_config(). */
static void serve_common_discovery(const uint8_t *req, int n,
				   const struct remappr_dongle_route_out *d)
{
	const uint8_t *inner = &req[1 + REMAPPR_UCH_LEN];
	int inner_len = n - (int)(1 + REMAPPR_UCH_LEN);

	if (inner_len < REMAPPR_CONTROL_REQ_HDR_LEN) {
		host_send_reply(d->ns, d->request_id, 0,
				inner_len >= 1 ? inner[0] : 0U,
				inner_len >= 2 ? inner[1] : 0U,
				REMAPPR_CTRL_ERR_ARG, NULL, 0);
		return;
	}

	uint8_t cmd = inner[0];
	uint8_t seq = inner[1];
	/* The argument as the header declares it; 0xFFFF (past any frame) when
	 * it claims more than the frame holds, which the verbs below refuse. */
	uint16_t alen = (uint16_t)(inner[2] | (inner[3] << 8));
	uint8_t data[48]; /* the personality map with its uid tail is 35 */

	if (alen > (uint16_t)(inner_len - REMAPPR_CONTROL_REQ_HDR_LEN)) {
		alen = UINT16_MAX;
	}
	struct remappr_dongle_self self;
	int dn;

	self_state(&self);
	switch (cmd) {
	case REMAPPR_CMD_GET_DEVICE_INFO:
		dn = remappr_dongle_self_device_info(&self, data, sizeof(data));
		break;
	case REMAPPR_CMD_GET_PERSONALITY_MAP:
		dn = remappr_dongle_self_personality(&self, data, sizeof(data));
		break;
	case REMAPPR_CMD_GET_LIMITS:
		/* Advertise the real inbound-queue depth (control_inq.h is sized
		 * from the same constant), not more than it holds. */
		dn = remappr_dongle_self_limits(&self, REMAPPR_CONTROL_MAX_OUTSTANDING,
						data, sizeof(data));
		break;
#if defined(CONFIG_REMAPPR_BOOTLOADER)
	case REMAPPR_CMD_FW_GET_INFO:
		/* Firmware update plan, phase 1a: paged, 46 B a page here. */
		dn = remappr_fw_info_page(&inner[REMAPPR_CONTROL_REQ_HDR_LEN], alen, data,
					  sizeof(data));
		break;
	case REMAPPR_CMD_ENTER_BOOTLOADER: {
		/* Not sealed: like the DONGLE mutations, gated by local USB access;
		 * the "DFU!" guard stops a stray frame. */
		int err = remappr_fw_enter_cmd(&inner[REMAPPR_CONTROL_REQ_HDR_LEN], alen);

		if (err == 0) {
			LOG_INF("Entering the bootloader on host request");
		}
		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				err == 0 ? REMAPPR_CTRL_OK
				: err == -EINVAL ? REMAPPR_CTRL_ERR_ARG
						 : REMAPPR_CTRL_ERR_STATE,
				NULL, 0);
		return;
	}
#endif
	default:
		serve_common_config(req, n, d, cmd, seq);
		return;
	}

	if (dn < 0) {
		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				REMAPPR_CTRL_ERR_ARG, NULL, 0);
		return;
	}
	host_send_reply(d->ns, d->request_id, 0, cmd, seq, REMAPPR_CTRL_OK,
			data, (uint16_t)dn);
}

/* ENTER_BOOTLOADER: reboot into the board's bootloader so the host can load
 * new firmware (control_cli.py update-dongle). Same local-USB possession gate as
 * the other DONGLE mutations (§7.2); the "DFU!" argument guards against a stray
 * frame, since the dongle relays nothing until it is reflashed or replugged.
 * The reply goes out first; the reboot follows ENTER_BOOTLOADER_DELAY_MS later.
 * @return the reply status. */
static uint8_t enter_bootloader(const uint8_t *arg, uint16_t arg_len)
{
#if defined(CONFIG_REMAPPR_BOOTLOADER)
	if (!remappr_bootloader_available()) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len != sizeof(enter_bootloader_arg) ||
	    memcmp(arg, enter_bootloader_arg, arg_len) != 0) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (remappr_bootloader_enter(ENTER_BOOTLOADER_DELAY_MS) != 0) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	LOG_INF("Entering the bootloader on host request");
	return REMAPPR_CTRL_OK;
#else
	ARG_UNUSED(arg);
	ARG_UNUSED(arg_len);
	return REMAPPR_CTRL_ERR_CMD; /* this board declares no bootloader entry */
#endif
}

/* Serve a DONGLE-namespace verb locally (target_node == 0, §5.9). The inner
 * frame is plaintext (discovery is in the open read set) right after the UCH. */
static void serve_dongle_ns(const uint8_t *req, int n,
			    const struct remappr_dongle_route_out *d)
{
	const uint8_t *inner = &req[1 + REMAPPR_UCH_LEN];
	int inner_len = n - (int)(1 + REMAPPR_UCH_LEN);

	if (d->ns != REMAPPR_NS_DONGLE || inner_len < REMAPPR_CONTROL_REQ_HDR_LEN) {
		/* Unknown namespace at the dongle, or a malformed inner frame. */
		host_send_reply(d->ns, d->request_id, 0,
				inner_len >= 1 ? inner[0] : 0U,
				inner_len >= 2 ? inner[1] : 0U,
				REMAPPR_CTRL_ERR_CMD, NULL, 0);
		return;
	}

	uint8_t cmd = inner[0];
	uint8_t seq = inner[1];
	uint16_t arg_len = (uint16_t)inner[2] | ((uint16_t)inner[3] << 8);
	const uint8_t *arg = &inner[REMAPPR_CONTROL_REQ_HDR_LEN];
	uint16_t avail = (uint16_t)(inner_len - REMAPPR_CONTROL_REQ_HDR_LEN);

	if (arg_len > avail) {
		arg_len = avail;
	}

	uint8_t data[DONGLE_NS_DATA_CAP];
	int dn;

	switch (cmd) {
	case DONGLE_VERB_LIST_NODES:
		/* Build the full record set for every bonded pipe; host_send_reply()
		 * fragments it into a §9.2 FRAG chain when it exceeds one report
		 * (>3 nodes), so LIST_NODES no longer truncates to ERR_ARG. */
		dn = remappr_dongle_ns_list_nodes(&hub, data, sizeof(data));
		break;
	case DONGLE_VERB_GET_NODE_INFO:
		if (arg_len < 2U) {
			host_send_reply(d->ns, d->request_id, 0, cmd, seq,
					REMAPPR_CTRL_ERR_ARG, NULL, 0);
			return;
		}
		dn = remappr_dongle_ns_get_node_info(
			&hub, (uint16_t)arg[0] | ((uint16_t)arg[1] << 8), data,
			sizeof(data));
		break;
	case DONGLE_VERB_GET_LINK_STATS:
		/* §16 observability: the live hop map, its generation counter and
		 * the current per-channel PER window — lets a host watch adaptive
		 * channel churn without a debugger on the dongle. */
		dn = remappr_dongle_ns_link_stats(&hub, data, sizeof(data));
		break;
	case DONGLE_VERB_CHANGE_CHANNELS:
		/* The map changes only when asked (nodes remember it). Same trust
		 * boundary as the pair window: local USB access. One roll-out at a
		 * time: a second request while one runs is ERR_STATE. */
		if (hub.chanmap.plan_active) {
			host_send_reply(d->ns, d->request_id, 0, cmd, seq,
					REMAPPR_CTRL_ERR_STATE, NULL, 0);
			return;
		}
		dn = remappr_dongle_ns_change_channels(&hub, arg, arg_len, data, sizeof(data));
		break;
	case DONGLE_VERB_GET_PIPE_TABLE:
		/* Raw pipe table (every pipe, bonded or not, + pair-window state):
		 * the diagnosis view behind LIST_NODES — incomplete bonds, stuck
		 * pairing reservations and §6.4 control leases all show here. */
		dn = remappr_dongle_ns_pipe_table(&hub, data, sizeof(data));
		break;
	case DONGLE_VERB_GET_MASTER:
		/* §5.9: the node record of the current topology master (a node whose
		 * v3 PAIR_REQ reported a MAIN election bit). No master bonded yet (or
		 * only v2/legacy nodes that carry no role) → ERR_STATE, distinct from a
		 * malformed request. */
		dn = remappr_dongle_ns_get_coordinator(&hub, data, sizeof(data));
		if (dn < 0) {
			host_send_reply(d->ns, d->request_id, 0, cmd, seq,
					REMAPPR_CTRL_ERR_STATE, NULL, 0);
			return;
		}
		break;
	/* OPEN_PAIR_WINDOW / FORGET_NODE mutate the dongle's pairing + bond table.
	 * The dongle holds NO §19 auth session of its own (the host connects to it
	 * unauthenticated, §7.2), so these are NOT sealed — instead they are gated by
	 * the same trust boundary as the physical pair button: local USB access. A
	 * remote pair-window open is no more privileged than pressing the button, and
	 * forget needs the same physical possession. (Dongle control is USB-only.) */
	case DONGLE_VERB_OPEN_PAIR_WINDOW: {
		bool open = (arg_len >= 1U) ? (arg[0] != 0U) : true;
		int r = dongle_pair_window_set(open);
		uint8_t state;

		if (r < 0) {
			/* Open refused: all 7 pipes already bonded (§15). */
			host_send_reply(d->ns, d->request_id, 0, cmd, seq,
					REMAPPR_CTRL_ERR_STATE, NULL, 0);
			return;
		}
		state = open ? 1U : 0U;
		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				REMAPPR_CTRL_OK, &state, 1);
		return;
	}
	case DONGLE_VERB_FORGET_NODE: {
		if (arg_len < 2U) {
			host_send_reply(d->ns, d->request_id, 0, cmd, seq,
					REMAPPR_CTRL_ERR_ARG, NULL, 0);
			return;
		}
		uint16_t sid = (uint16_t)arg[0] | ((uint16_t)arg[1] << 8);
		int pipe = remappr_hub_short_id_to_pipe(&hub, sid);

		if (pipe < 0) {
			/* No bonded node with that short-id. */
			host_send_reply(d->ns, d->request_id, 0, cmd, seq,
					REMAPPR_CTRL_ERR_ARG, NULL, 0);
			return;
		}
		/* Tell the node it's been forgotten so it re-arms at once (§17 re-pair
		 * fast-path) — sealed under the live session, queued BEFORE the unbond
		 * tears that session down. An offline node yields EINVAL (no session)
		 * and re-arms via its own resume-failure fallback instead. */
		struct remappr_hub_out rout;

		if (remappr_hub_revoke(&hub, (uint8_t)pipe, &rout) ==
		    REMAPPR_HUB_ACT_TX) {
			tx_queue_push(rout.tx, rout.tx_len);
		}
		(void)remappr_hub_unbond(&hub, (uint8_t)pipe);  /* in-RAM teardown */
		(void)remappr_dongle_bonds_delete((uint8_t)pipe); /* persisted bond */
		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				REMAPPR_CTRL_OK, NULL, 0);
		return;
	}
	case DONGLE_VERB_CLEAR_ALL_BONDS: {
		/* Factory-clear the whole bond table (pipes 1..7), in RAM and at rest,
		 * regardless of short-id. FORGET_NODE cannot remove an incomplete bond
		 * that never got a short-id (remappr_hub_short_id_to_pipe rejects sid 0),
		 * so a table full of those is otherwise unrecoverable. Same local-USB
		 * possession gate as FORGET_NODE. Replies with the count actually unbonded. */
		uint8_t cleared = 0;

		for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST;
		     p++) {
			/* Revoke each ONLINE node first (sealed, queued before its
			 * session is torn down) so it re-arms at once; offline pipes
			 * just unbond and re-pair via the node-side fallback. */
			struct remappr_hub_out rout;

			if (remappr_hub_revoke(&hub, p, &rout) == REMAPPR_HUB_ACT_TX) {
				tx_queue_push(rout.tx, rout.tx_len);
			}
			if (remappr_hub_unbond(&hub, p) == REMAPPR_RP_OK) {
				cleared++;
			}
			(void)remappr_dongle_bonds_delete(p); /* drop any persisted bond */
		}
		LOG_INF("CLEAR_ALL_BONDS: %u pipe(s) unbonded", cleared);
		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				REMAPPR_CTRL_OK, &cleared, 1);
		return;
	}
	case DONGLE_VERB_ENTER_BOOTLOADER:
		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				enter_bootloader(arg, arg_len), NULL, 0);
		return;
	case DONGLE_VERB_SET_NKRO: {
		/* Route relayed keystrokes out the NKRO interface (1) or the boot
		 * 6KRO interface (0, the BIOS-safe default). No arg = query only.
		 * Cosmetic host-facing routing, same local-USB possession gate as
		 * OPEN_PAIR_WINDOW (the dongle holds no §19 session, §7.2); the
		 * choice persists in the settings store. Reply: current state. */
		if (arg_len >= 1U) {
			remappr_dongle_usb_nkro_set(arg[0] != 0U);
		}
		uint8_t state = remappr_dongle_usb_nkro_get() ? 1U : 0U;

		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				REMAPPR_CTRL_OK, &state, 1);
		return;
	}
	default:
		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				REMAPPR_CTRL_ERR_CMD, NULL, 0);
		return;
	}

	if (dn < 0) {
		/* Unknown short-id or response too large for one report. */
		host_send_reply(d->ns, d->request_id, 0, cmd, seq,
				REMAPPR_CTRL_ERR_ARG, NULL, 0);
		return;
	}
	host_send_reply(d->ns, d->request_id, 0, cmd, seq, REMAPPR_CTRL_OK, data,
			(uint16_t)dn);
}

/* Inject a host frame as a CTRL downlink to a node (target_node != 0, §6.2).
 *
 * §6.4 owner isolation: the dongle forwards the verbatim 0xE2 frame (sealed
 * end-to-end app<->node when mutating) and holds no auth session for it — the
 * CTRL payload is the 0xE2 frame byte-for-byte, no room for a relay header. The
 * relay owner is therefore a RELAY-LOCAL lease keyed on (origin_transport,
 * target_node) (target_node maps 1:1 to a pipe), never serialized: a handshake
 * from a DIFFERENT origin to a node whose relayed session is live is refused
 * here (ERR_AUTH) so it cannot reach the node and reset the established host's
 * session. This is DEFENSE-IN-DEPTH — the node also enforces single-active-
 * connection end-to-end (a BEGIN no longer drops a live session before the bond
 * gate, §19). With one host transport (USB) the guard is inert today; it gates
 * once a second origin (BLE-via-dongle) exists. Reply correlation stays keyed on
 * (origin, target_node, request_id) in the pending table. */
static void relay_to_node(const uint8_t *req, int n,
			  const struct remappr_dongle_route_out *d)
{
	struct remappr_hub_out out;
	uint32_t now = k_uptime_get_32();
	bool is_handshake = remappr_hub_frame_is_handshake(req, (size_t)n);

	if (remappr_hub_relay_handshake_blocks(&hub, d->pipe, REMAPPR_ORIGIN_USB,
					       is_handshake, now)) {
		/* A different origin owns this node's live relayed session: refuse the
		 * barge-in handshake at the relay (do NOT forward / touch the node). */
		host_send_reply(d->ns, d->request_id, d->target_node, 0, 0,
				REMAPPR_CTRL_ERR_AUTH, NULL, 0);
		return;
	}

	/* The dongle's own identity ask holds this (node, request_id): a second
	 * request would steal or lose its reply. The host retries. */
	if (remappr_hub_pending_clash(&hub, REMAPPR_ORIGIN_USB, d->target_node,
				      d->request_id)) {
		host_send_reply(d->ns, d->request_id, d->target_node, 0, 0,
				REMAPPR_CTRL_ERR_STATE, NULL, 0);
		return;
	}

	int act = remappr_hub_tx_control(&hub, d->pipe, req, (size_t)n, &out);

	if (act != REMAPPR_HUB_ACT_TX) {
		/* No session / oversize / crypto: answer the host now rather than
		 * leaving it to time out (§10). */
		host_send_reply(d->ns, d->request_id, d->target_node, 0, 0,
				REMAPPR_CTRL_ERR_STATE, NULL, 0);
		return;
	}
	/* Reliable ACK'd unicast to the node's bonded pipe (not the broadcast
	 * beacon path): a lost §6 request downlink is HW-retransmitted by ESB. */
	ctrl_dl_push(d->pipe, out.tx, out.tx_len);

	/* Table the request so the async reply routes back (0xFF is not tabled —
	 * fire-and-forget, no reply expected). A full table -> immediate ERR_STATE. */
	if (remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, d->target_node,
				    d->request_id, d->ns,
				    now) == REMAPPR_RP_ENOSPC) {
		host_send_reply(d->ns, d->request_id, d->target_node, 0, 0,
				REMAPPR_CTRL_ERR_STATE, NULL, 0);
		return;
	}

	/* Claim/refresh the (origin, node) relay lease now the frame is forwarded. */
	remappr_hub_relay_owner_after(&hub, d->pipe, REMAPPR_ORIGIN_USB,
				      is_handshake, now);
}

/* A host control frame arrived on the vendor-HID interface (RUCP §6.2 step 1). */
static void host_control_in(const uint8_t *req, int n)
{
	struct remappr_dongle_route_out d;

	(void)remappr_dongle_route_decide(&hub, req, (size_t)n, &d);

	switch (d.kind) {
	case REMAPPR_ROUTE_LOCAL_NS:
		/* target_node == 0: COMMON discovery identifies the dongle (§7.2);
		 * the DONGLE namespace serves the node roster (§5.9). */
		if (d.ns == REMAPPR_NS_COMMON) {
			serve_common_discovery(req, n, &d);
		} else {
			serve_dongle_ns(req, n, &d);
		}
		break;
	case REMAPPR_ROUTE_RELAY:
		relay_to_node(req, n, &d);
		break;
	case REMAPPR_ROUTE_NO_NODE:
		/* Addressed to an unknown node: synthetic ERR_STATE (§10). */
		host_send_reply(d.ns, d.request_id, d.target_node, 0, 0,
				REMAPPR_CTRL_ERR_STATE, NULL, 0);
		break;
	case REMAPPR_ROUTE_DROP:
	default:
		break; /* not a RUCP frame — ignore */
	}
}

#if REMAPPR_IDENTITY_NODES_MAX > 0
/* Node UIDs for the identity report (usb-ids plan 12.6): the dongle asks each
 * secured node for its identity, one node at a time, and keeps the UID beside
 * the bond. A node that does not answer with one (older firmware) is asked
 * again after its link comes back, or after SELF_RETRY_MS. A node that
 * coordinates a cluster is asked each SELF_RETRY_MS, so the report keeps its
 * member list current. */
/* Replies match on (node, request_id): neither side sends while the other holds
 * this id to the same node (remappr_hub_pending_clash). */
#define SELF_REQUEST_ID 0xFEU
/* A node that gave no UID (older firmware, or a reply lost) is asked again
 * after this long, so an update behind a live link is still picked up; a
 * coordinator too, so a member that joins shows within this long. */
#define SELF_RETRY_MS 10000U

static struct {
	bool busy;          /* an ask is out */
	uint8_t pipe;       /* ... to this pipe */
	uint8_t asked;      /* bit n: pipe n asked since its link came up */
	uint32_t retry_at;  /* when every unknown node may be asked again */
	struct remappr_hub_uid_rx rx;
} self_uid;

static void self_uid_poll(uint32_t now)
{
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		const bool secured = hub.pipe[p].session_up &&
				     (hub.failsafe.roster & (uint8_t)BIT(p)) != 0U;

		if (!secured) {
			self_uid.asked &= (uint8_t)~BIT(p); /* ask again when back */
		}
	}
	if (self_uid.busy) {
		return;
	}
	if ((int32_t)(now - self_uid.retry_at) >= 0) {
		self_uid.asked = 0U; /* only pipes whose UID is still unknown are asked */
		self_uid.retry_at = now + SELF_RETRY_MS;
	}

	const int pipe = remappr_hub_uid_wanted(&hub, self_uid.asked);

	if (pipe < 0) {
		return;
	}
	const uint16_t node = hub.pipe[pipe].short_id;

	if (remappr_hub_pending_clash(&hub, REMAPPR_ORIGIN_SELF, node,
				      SELF_REQUEST_ID)) {
		return; /* the host holds this id to the node: ask on a later poll */
	}
	self_uid.asked |= (uint8_t)BIT(pipe);

	/* A whole report, as a host sends: the rest is zero. */
	const uint8_t req[REMAPPR_CONTROL_USB_REPORT_LEN] = {
		REMAPPR_CONTROL_UNIVERSAL_TAG, REMAPPR_UCH_VERSION, REMAPPR_NS_COMMON, 0U,
		SELF_REQUEST_ID, (uint8_t)node, (uint8_t)(node >> 8), 0U, 0U,
		REMAPPR_CMD_GET_IDENTITY, 0U, 0U, 0U, /* cmd | seq | u16 arg_len = 0 */
	};
	struct remappr_hub_out out;

	if (remappr_hub_tx_control(&hub, (uint8_t)pipe, req, sizeof(req), &out) !=
	    REMAPPR_HUB_ACT_TX) {
		return;
	}
	ctrl_dl_push((uint8_t)pipe, out.tx, out.tx_len);
	if (remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_SELF, node, SELF_REQUEST_ID,
				    REMAPPR_NS_COMMON, now) != REMAPPR_RP_OK) {
		return; /* table full: the reply is dropped as unsolicited */
	}
	self_uid.busy = true;
	self_uid.pipe = (uint8_t)pipe;
	self_uid.rx.len = 0U;
}

void self_reply(const uint8_t *frame, size_t len, uint8_t pipe)
{
	uint8_t uid[REMAPPR_NODE_UID_LEN];

	if (!self_uid.busy || pipe != self_uid.pipe) {
		return;
	}

	const int r = remappr_hub_uid_reply(&self_uid.rx, frame, len, uid);

	if (r == 0) {
		return; /* more fragments */
	}
	self_uid.busy = false;
	if (r != 1) {
		return;
	}
#if REMAPPR_HUB_NODE_MEMBERS > 0
	/* Inner response: cmd | seq | status | 0 | u16 len | identity block. */
	(void)remappr_hub_set_node_members(&hub, pipe, &self_uid.rx.buf[6],
					   self_uid.rx.len - 6U);
#endif
	const bool known = (hub.uid_known & BIT(pipe)) != 0U &&
			   memcmp(hub.node_uid[pipe], uid, sizeof(uid)) == 0;

	/* A coordinator is asked again each round: store its UID only once. */
	if (!known && remappr_hub_set_node_uid(&hub, pipe, uid) == REMAPPR_RP_OK) {
		if (remappr_dongle_bonds_store_uid(pipe, uid) != 0) {
			LOG_WRN("Node UID on pipe %u not stored", pipe);
		}
		LOG_INF("Node on pipe %u identified", pipe);
	}
}

/* The identity report's node fields (lib/identity), built on the USB thread:
 * the hub's UID table is published with release/acquire, the other bits are
 * single bytes. */
size_t remappr_identity_nodes(struct remappr_identity_node *out, size_t cap)
{
	return remappr_hub_identity_nodes(&hub, out, cap);
}
#else
void self_reply(const uint8_t *frame, size_t len, uint8_t pipe)
{
	ARG_UNUSED(frame);
	ARG_UNUSED(len);
	ARG_UNUSED(pipe);
}
#endif

/* Drain all queued host control requests (called from the main loop). */
void host_control_poll(void)
{
	uint8_t req[REMAPPR_CONTROL_USB_REPORT_LEN];
	int n;

	while ((n = remappr_control_usb_poll(req, sizeof(req))) > 0) {
		host_control_in(req, n);
	}
#if REMAPPR_IDENTITY_NODES_MAX > 0
	self_uid_poll(k_uptime_get_32());
#endif
}

/* Time out relayed requests whose node never answered: synthetic host ERR_STATE
 * carrying the original (target_node, request_id, ns) (§10). */
void expire_pending(uint32_t now_ms)
{
	struct remappr_hub_pending exp[REMAPPR_HUB_PENDING_MAX];
	size_t n = remappr_hub_pending_expire(&hub, now_ms, exp, ARRAY_SIZE(exp));

	for (size_t i = 0; i < n; i++) {
		if (exp[i].origin == REMAPPR_ORIGIN_SELF) {
#if REMAPPR_IDENTITY_NODES_MAX > 0
			self_uid.busy = false; /* asked again after a reconnect */
#endif
			continue;
		}
		host_send_reply(exp[i].ns, exp[i].request_id, exp[i].target_node,
				0, 0, REMAPPR_CTRL_ERR_STATE, NULL, 0);
	}
}

#endif /* CONFIG_REMAPPR_CONTROL_USB */
