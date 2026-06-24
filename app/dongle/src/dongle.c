/*
 * Remappr dongle receiver loop (architecture plan §15/§16/§17, M7.3b).
 *
 * Single-threaded glue around lib/dongle_hub: the main loop owns the hub
 * (it is not thread-safe) and multiplexes two inputs — received ESB
 * payloads and the pairing button, both queued from interrupt context —
 * with the beacon-period schedule. Once per period (8 ms at the 2 Mbps
 * tier) it transmits the sync beacon plus any queued downlink frames in
 * the PTX window, advances the hub failsafe, and times out the pairing
 * window. Hub actions fan out to the composite USB device, the downlink
 * TX queue and the settings-backed bond store.
 *
 * Two clocks, deliberately distinct (§15 clock contract):
 *   - hub_rx/hub_tick get raw 32-bit uptime µs — the failsafe compares by
 *     unsigned difference, so the ~71 min wrap is harmless;
 *   - the beacon carries epoch µs, re-zeroed at a period boundary long
 *     before 2^32 (devices re-anchor on every beacon, so the jump is free).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "dongle.h"
#include "bonds.h"
#include "led.h"
#include "usb.h"

#include <remappr/radio_phy.h>

#include <string.h>

#include <remappr/dongle_hub.h>
#include <remappr/radio_proto.h>
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control.h>      /* RUCP UCH/status constants for the relay (§6/§10) */
#include <remappr/control_frag.h> /* §9.2 FRAG: split an oversized reply into frames */
#include <remappr/control_usb.h>  /* host control transport */
#endif

#include <zephyr/devicetree.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_dongle_hub, LOG_LEVEL_INF);

/* ---- event plumbing (IRQ -> main loop) -------------------------------------- */

enum dongle_evt_type {
	EVT_RX = 0,
	EVT_PAIR_BUTTON,
};

struct dongle_evt {
	uint8_t type;
	uint8_t pipe;
	uint8_t len;
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};

K_MSGQ_DEFINE(evt_q, sizeof(struct dongle_evt), 16, 4);

static void radio_rx_cb(uint8_t pipe, const uint8_t *data, uint8_t len)
{
	struct dongle_evt evt = { .type = EVT_RX, .pipe = pipe, .len = len };

	if (len > sizeof(evt.data)) {
		return;
	}
	memcpy(evt.data, data, len);

	if (k_msgq_put(&evt_q, &evt, K_NO_WAIT) != 0) {
		/* Input frames are full-state — the next one resyncs (§15). */
		LOG_WRN("Event queue full, frame dropped");
	}
}

static void button_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type != INPUT_EV_KEY || evt->code != INPUT_KEY_0 ||
	    evt->value == 0) {
		return;
	}

	struct dongle_evt e = { .type = EVT_PAIR_BUTTON };

	(void)k_msgq_put(&evt_q, &e, K_NO_WAIT);
}

INPUT_CALLBACK_DEFINE(NULL, button_cb, NULL);

/* ---- downlink TX queue (drained in the next beacon window) ------------------- */

#define TX_QUEUE_DEPTH 4

struct tx_frame {
	uint8_t len;
	/* Sized for the largest downlink: a sealed CTRL relay frame is
	 * REMAPPR_RADIO_PKT_MAX (HDR + CTRL_MAX + MIC_CTRL); pairing/session
	 * handshake frames are smaller and unaffected. */
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};

static struct tx_frame tx_queue[TX_QUEUE_DEPTH];
static uint8_t tx_queue_count;

static void tx_queue_push(const uint8_t *data, uint8_t len)
{
	if (tx_queue_count >= TX_QUEUE_DEPTH || len > sizeof(tx_queue[0].data)) {
		LOG_WRN("Downlink queue full, frame dropped");
		return;
	}
	tx_queue[tx_queue_count].len = len;
	memcpy(tx_queue[tx_queue_count].data, data, len);
	tx_queue_count++;
}

/* ---- hub + schedule state ----------------------------------------------------- */

/* §15 2 Mbps-tier grid, read from the shared CONFIG_REMAPPR_RADIO_TDMA_* knobs
 * (lib/radio_proto/Kconfig) so it CANNOT drift from the device grid in
 * radio_link.c — both ends read the same symbols. Defaults: 32 ticks x 250 us
 * (4 kHz tick cap) -> 8 ms beacon period; kbd_every=4 = a 1 kHz keyboard slot
 * (the dongle's Full-Speed USB polls at 1 kHz). The always-on PRX receives
 * input in any slot, but identical grids preserve the shared §15 schedule. */
static const struct remappr_tdma_config tdma_grid = {
	.tick_us = CONFIG_REMAPPR_RADIO_TDMA_TICK_US,
	.ticks = CONFIG_REMAPPR_RADIO_TDMA_TICKS,
	.kbd_every = CONFIG_REMAPPR_RADIO_TDMA_KBD_EVERY,
	.kbd_phase = CONFIG_REMAPPR_RADIO_TDMA_KBD_PHASE,
};

/*
 * Hop-map seed until the §16 link-up energy scan lands (bench work): 16
 * channels spread across the band, interleaved so the initial 8-entry map
 * (the first 8) already spans it. remappr_chanmap swaps the bad ones out
 * at runtime either way.
 *
 * Config-driven per the universal-config mandate: the seed comes from the
 * board's `remappr,radio-config` devicetree node (channel-seed). The literal
 * fallback applies only to builds without that node (e.g. the native_sim CI
 * smoke), and reproduces the historical seed byte-for-byte.
 */
#define DONGLE_RADIO_NODE DT_NODELABEL(remappr_radio)
#if DT_NODE_HAS_PROP(DONGLE_RADIO_NODE, channel_seed)
static const uint8_t allowed_channels[] = DT_PROP(DONGLE_RADIO_NODE, channel_seed);
#else
static const uint8_t allowed_channels[] = {
	4, 30, 54, 78, 8, 34, 58, 82,
	12, 38, 62, 86, 16, 42, 66, 90,
};
#endif

#define PAIR_WINDOW_MS CONFIG_REMAPPR_DONGLE_PAIR_WINDOW_MS /* §17 button-press TOFU window */

static struct remappr_hub hub; /* zero-initialized per radio_crypto.h rule */
static uint64_t epoch_base_us;
static bool pair_open;
static uint64_t pair_deadline_us;

static uint64_t now_us64(void)
{
	return k_ticks_to_us_floor64(k_uptime_ticks());
}

/* ---- hub action fan-out --------------------------------------------------------- */

static void submit_warn(const char *what, int err)
{
	if (err != 0 && err != -EAGAIN) {
		LOG_WRN("%s submit failed (%d)", what, err);
	}
}

static void pair_window_set(bool open)
{
	int ret = remappr_hub_pair_window(&hub, open);

	if (open) {
		if (ret < 0) {
			LOG_WRN("Pairing window refused (%d)", ret);
			return;
		}
		pair_open = true;
		pair_deadline_us = now_us64() + (uint64_t)PAIR_WINDOW_MS * 1000U;
		remappr_dongle_led_pairing(true);
		LOG_INF("Pairing window open (pipe %d reserved)", ret);
	} else {
		pair_open = false;
		remappr_dongle_led_pairing(false);
		LOG_INF("Pairing window closed");
	}
}

/*
 * Bench/HIL affordance (CONFIG_REMAPPR_DONGLE_AUTO_PAIR, default n): a headless
 * J-Link rig has no pair button wired, so re-open the §17 pairing/TOFU window
 * whenever policy closed it. Invoked ONLY at the close transitions (boot, 30 s
 * timeout, post-bond) — never per beacon — so it issues exactly one re-arm per
 * close and does not spam once all pipes are bonded (the window returns
 * -EINVAL and stays closed). Compiles to nothing in production, leaving the
 * window strictly button-gated (EVT_PAIR_BUTTON).
 */
static void auto_pair_rearm(void)
{
#if defined(CONFIG_REMAPPR_DONGLE_AUTO_PAIR)
	if (!pair_open) {
		pair_window_set(true);
	}
#endif
}

static void execute_actions(int actions, const struct remappr_hub_out *out)
{
	if (actions <= 0) {
		return;
	}

	if (actions & REMAPPR_HUB_ACT_KBD_REPORT) {
		submit_warn("kbd", remappr_dongle_usb_kbd(out->kbd));
	}
	if (actions & REMAPPR_HUB_ACT_MOUSE_REPORT) {
		submit_warn("mouse", remappr_dongle_usb_mouse(&out->mouse));
	}
	if (actions & REMAPPR_HUB_ACT_CONSUMER) {
		submit_warn("consumer", remappr_dongle_usb_consumer(out->consumer));
	}
	if (actions & REMAPPR_HUB_ACT_SYSTEM) {
		submit_warn("system", remappr_dongle_usb_system(out->system));
	}
	if (actions & REMAPPR_HUB_ACT_TX) {
		tx_queue_push(out->tx, out->tx_len);
	}
	if (actions & REMAPPR_HUB_ACT_BOND_STORE) {
		int err = remappr_dongle_bonds_store(out->bond);

		if (err) {
			LOG_ERR("Bond store failed (%d)", err);
		} else {
			remappr_dongle_led_bonded();
			LOG_INF("Device type %u bonded on pipe %u",
				out->bond->device_type, out->bond->pipe);
		}
		/* One pairing per button press (§17). */
		pair_window_set(false);
		auto_pair_rearm();
	}
	if (actions & REMAPPR_HUB_ACT_CTRL_RX) {
#if defined(CONFIG_REMAPPR_CONTROL_USB)
		/* RUCP §6 reply leg: a node answered a relayed request. Match it to
		 * a pending entry (keyed on the pipe's short-id + the cleartext UCH
		 * request_id) and forward the verbatim 0xE2 frame to the host. An
		 * unsolicited/late reply has no pending entry and is dropped. */
		uint8_t origin = REMAPPR_ORIGIN_USB;

		if (remappr_hub_match_reply(&hub, out->ctrl, out->ctrl_len,
					    out->ctrl_pipe, &origin) == REMAPPR_RP_OK) {
			(void)remappr_control_usb_send(out->ctrl, out->ctrl_len);
		} else {
			LOG_DBG("Unsolicited control reply (%u B) from pipe %u dropped",
				out->ctrl_len, out->ctrl_pipe);
		}
#else
		LOG_INF("Control fragment (%u B) from pipe %u dropped — no host transport",
			out->ctrl_len, out->ctrl_pipe);
#endif
	}
	if (actions & REMAPPR_HUB_ACT_LINK_DROP) {
		LOG_WRN("Link dropped on pipe %u (MIC-failure limit)",
			out->drop_pipe);
	}
}

/* LD1 link indicator: solid once any pipe has a live session, blinking while
 * the dongle is unlinked. Cheap enough to recompute each beacon. */
static void update_link_led(void)
{
	for (uint8_t i = 1; i <= REMAPPR_RADIO_MAX_DEVICES; i++) {
		if (hub.pipe[i].session_up) {
			remappr_dongle_led_link(true);
			return;
		}
	}
	remappr_dongle_led_link(false);
}

/* ---- RUCP §6 control relay (app <-> dongle <-> node) ------------------------- */
#if defined(CONFIG_REMAPPR_CONTROL_USB)

/* DONGLE-namespace verbs served locally (RUCP §5.9, target_node == 0). */
#define DONGLE_VERB_LIST_NODES    0x01
#define DONGLE_VERB_GET_NODE_INFO 0x02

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

	int act = remappr_hub_tx_control(&hub, d->pipe, req, (size_t)n, &out);

	if (act != REMAPPR_HUB_ACT_TX) {
		/* No session / oversize / crypto: answer the host now rather than
		 * leaving it to time out (§10). */
		host_send_reply(d->ns, d->request_id, d->target_node, 0, 0,
				REMAPPR_CTRL_ERR_STATE, NULL, 0);
		return;
	}
	tx_queue_push(out.tx, out.tx_len);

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
		serve_dongle_ns(req, n, &d);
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

/* Drain all queued host control requests (called from the main loop). */
static void host_control_poll(void)
{
	uint8_t req[REMAPPR_CONTROL_USB_REPORT_LEN];
	int n;

	while ((n = remappr_control_usb_poll(req, sizeof(req))) > 0) {
		host_control_in(req, n);
	}
}

/* Time out relayed requests whose node never answered: synthetic host ERR_STATE
 * carrying the original (target_node, request_id, ns) (§10). */
static void expire_pending(uint32_t now_ms)
{
	struct remappr_hub_pending exp[REMAPPR_HUB_PENDING_MAX];
	size_t n = remappr_hub_pending_expire(&hub, now_ms, exp, ARRAY_SIZE(exp));

	for (size_t i = 0; i < n; i++) {
		host_send_reply(exp[i].ns, exp[i].request_id, exp[i].target_node,
				0, 0, REMAPPR_CTRL_ERR_STATE, NULL, 0);
	}
}

#endif /* CONFIG_REMAPPR_CONTROL_USB */

/* ---- beacon window ------------------------------------------------------------- */

static void beacon_window(uint64_t now)
{
	struct remappr_hub_out out;
	uint8_t beacon[REMAPPR_RADIO_BEACON_WIRE_MAX];
	uint64_t epoch64 = now - epoch_base_us;
	uint32_t period_us = remappr_tdma_period_us(&tdma_grid);

	/* Re-zero the epoch at a period boundary long before u32 wrap. */
	if (epoch64 >= BIT64(31)) {
		epoch_base_us = now;
		epoch64 = 0;
	}

	uint32_t epoch = (uint32_t)epoch64;
	uint32_t period_num = epoch / period_us;
	uint8_t channel =
		remappr_hub_channel(&hub, period_num / REMAPPR_RADIO_HOP_PERIODS);

	/* §16 radio cadence: each PTX→PRX beacon flip is a full ESB re-init, so
	 * flipping every 8 ms period deafens the PRX (HW-confirmed). The channel
	 * dwells for REMAPPR_RADIO_HOP_PERIODS periods (the device predicts the
	 * same schedule); beacon once per dwell — at its first period — and then
	 * just HOLD that channel in PRX for the rest of the dwell. The device
	 * transmits its uplinks on the same dwell channel, so they are received
	 * without any per-period re-tune. */
	if ((period_num % REMAPPR_RADIO_HOP_PERIODS) == 0U) {
		int len = remappr_hub_beacon(&hub, epoch, beacon, sizeof(beacon));

		if (len < 0) {
			LOG_ERR("Beacon build failed (%d)", len);
		} else if (remappr_phy_hub.window_begin(channel) != 0) {
			LOG_ERR("Beacon window begin failed");
		} else {
			(void)remappr_phy_hub.window_tx(beacon, (size_t)len);

			/* Downlink (pairing/session) frames ride right behind
			 * the beacon, while devices listen on the beacon
			 * address. */
			for (uint8_t i = 0; i < tx_queue_count; i++) {
				(void)remappr_phy_hub.window_tx(tx_queue[i].data,
							      tx_queue[i].len);
			}
			tx_queue_count = 0;

			if (remappr_phy_hub.window_end() != 0) {
				LOG_ERR("RX resume failed");
			}
		}
	}

	/* Failsafe + housekeeping ride every period, beacon or not. */
	int actions = remappr_hub_tick(&hub, (uint32_t)now, &out);

	execute_actions(actions, &out);

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Expire relayed control requests a node never answered (§10). */
	expire_pending(k_uptime_get_32());
#endif

	if (pair_open && now >= pair_deadline_us) {
		pair_window_set(false);
		auto_pair_rearm();
	}

	update_link_led();
}

/* ---- event handling -------------------------------------------------------------- */

static void handle_event(const struct dongle_evt *evt)
{
	struct remappr_hub_out out;
	uint64_t now = now_us64();

	switch (evt->type) {
	case EVT_RX: {
		int actions = remappr_hub_rx(&hub, evt->pipe, evt->data,
					     evt->len, k_uptime_get_32(),
					     (uint32_t)now, &out);

		if (actions < 0) {
			LOG_DBG("Frame from pipe %u rejected (%d)", evt->pipe,
				actions);
			return;
		}
		execute_actions(actions, &out);
		break;
	}
	case EVT_PAIR_BUTTON:
		pair_window_set(!pair_open);
		break;
	default:
		break;
	}
}

/* ---- bring-up + main loop ----------------------------------------------------------- */

/*
 * ESB addressing: pipe 0 is the well-known pairing/beacon address; pipes
 * 1..7 get a per-dongle base + prefixes derived from the hardware device ID,
 * so they are stable across boots (bonded devices persist them) with no
 * settings traffic. The ID is random per chip — address-quality pathologies
 * (0x55/0xAA-like patterns, §16) are a bench concern, not a logic one.
 */
static void make_addresses(uint8_t base1[4], uint8_t prefixes[8])
{
	uint8_t devid[8] = {0};
	ssize_t got = hwinfo_get_device_id(devid, sizeof(devid));

	if (got < (ssize_t)sizeof(devid)) {
		LOG_WRN("Short device ID (%d), padding with zeros", (int)got);
	}

	memcpy(base1, devid, 4);

	prefixes[0] = REMAPPR_RADIO_PAIR_ADDR_PREFIX;
	/* Same high bits, distinct low 3 bits: 7 unique prefixes, and never
	 * equal to the pairing prefix (its low 3 bits are 0, i is not). */
	for (uint8_t i = 1; i <= REMAPPR_RADIO_MAX_DEVICES; i++) {
		prefixes[i] = (uint8_t)((devid[4] & 0xF8U) | i);
	}
}

int remappr_dongle_run(void)
{
	struct remappr_hub_bond bonds[REMAPPR_RADIO_MAX_DEVICES];
	struct remappr_hub_config cfg = {
		.proto_min = REMAPPR_RADIO_PROTO_VERSION,
		.proto_max = REMAPPR_RADIO_PROTO_VERSION,
	};
	uint8_t prefixes[8];
	int err;

	remappr_dongle_led_init();

	/* USB HID is how keys reach the host, but it is not required to run the
	 * 2.4 GHz receiver (pairing + beaconing are radio-side). Keep going on a
	 * USB failure rather than killing the receiver — e.g. a host that never
	 * raises VBUS still leaves the radio link fully functional. */
	err = remappr_dongle_usb_init();
	if (err) {
		LOG_WRN("USB HID unavailable (%d) — running radio-only", err);
	}

	int bond_count = remappr_dongle_bonds_load(bonds, ARRAY_SIZE(bonds));

	if (bond_count < 0) {
		bond_count = 0; /* run unpaired rather than not at all */
	}

	make_addresses(cfg.addr_base, prefixes);
	memcpy(cfg.addr_prefix, prefixes, sizeof(cfg.addr_prefix));

	err = remappr_hub_init(&hub, &cfg, allowed_channels,
			       ARRAY_SIZE(allowed_channels),
			       REMAPPR_RADIO_HOP_MIN, bonds,
			       (size_t)bond_count);
	if (err != REMAPPR_RP_OK) {
		LOG_ERR("Hub init failed (%d)", err);
		return -EIO;
	}

	uint32_t period_us = remappr_tdma_period_us(&tdma_grid);

	epoch_base_us = now_us64();

	err = remappr_phy_hub.init(cfg.addr_base, prefixes,
				   remappr_hub_channel(&hub, 0),
				   radio_rx_cb);
	if (err) {
		return err;
	}

	LOG_INF("Receiver up: %d bond(s), period %u us", bond_count, period_us);

	/* No-op in production; opens the pairing window at boot on bench builds. */
	auto_pair_rearm();

	uint64_t next_beacon = now_us64();

	while (true) {
		uint64_t now = now_us64();

		if (now >= next_beacon) {
			beacon_window(now);
			do {
				next_beacon += period_us;
			} while (next_beacon <= now_us64());
			continue;
		}

#if defined(CONFIG_REMAPPR_CONTROL_USB)
		/* Host control frames (RUCP §6) arrive on the vendor-HID OUT
		 * endpoint and queue from USB context; drain them here. */
		host_control_poll();
#endif

		struct dongle_evt evt;

		if (k_msgq_get(&evt_q, &evt,
			       K_USEC((uint32_t)(next_beacon - now))) == 0) {
			handle_event(&evt);
		}
	}

	return 0;
}
