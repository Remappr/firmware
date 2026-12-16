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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "dongle.h"
#include "bonds.h"
#include "usb.h"

#include <remappr/app_loop.h>
#include <remappr/watchdog.h>
#include <remappr/radio_phy.h>
#include <remappr/relay_timing.h> /* link speed plan S3 legs 1 + 5 */

#include <string.h>

#include <remappr/crypto_core.h> /* remappr_crypto_zeroize: transient LTK copies */
#include <remappr/dongle_hub.h>
#include <remappr/radio_proto.h>
#include <remappr/status_led.h> /* link / pairing / bonded LEDs, from devicetree */
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h>  /* host control transport (execute_actions reply leg) */
#endif

#include "dongle_config.h"
#include "dongle_internal.h"

#include <zephyr/devicetree.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_dongle_hub, CONFIG_REMAPPR_DONGLE_LOG_LEVEL);

/* ---- event plumbing (IRQ -> main loop) -------------------------------------- */

enum dongle_evt_type {
	EVT_RX = 0,
	EVT_PAIR_BUTTON,
	EVT_ACK_DELIVERED, /* the armed control downlink reached its node (S1) */
};

struct dongle_evt {
	uint8_t type;
	uint8_t pipe;
	uint8_t len;
	int8_t  rssi; /**< dBm of the received packet (§5.9 node directory) */
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	uint32_t rx_stamp; /**< radio IRQ time, for leg DONGLE_UP */
#endif
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};

K_MSGQ_DEFINE(evt_q, sizeof(struct dongle_evt), CONFIG_REMAPPR_DONGLE_EVT_QUEUE_DEPTH, 4);

static void radio_rx_cb(uint8_t pipe, const uint8_t *data, uint8_t len, int8_t rssi)
{
	/* IRQ context: the RSSI rides the queue like the payload — the §5.9 node
	 * directory is touched by handle_event() on the dongle thread, never here. */
	struct dongle_evt evt = { .type = EVT_RX, .pipe = pipe, .len = len,
				  .rssi = rssi };

#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	evt.rx_stamp = remappr_relay_timing_stamp();
#endif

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

#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
static atomic_t ack_armed_id; /* see ctrl_dl_arm(); read here in the radio IRQ */

/* Radio IRQ: the node sent a new frame after the ACK that carried the armed
 * payload, so it has it. The PHY raises this only for the payload armed right
 * now, so the id read here names that frame even if the loop has re-armed by
 * the time it handles the event (data[0], handle_event). */
static void ack_delivered_cb(uint8_t pipe)
{
	struct dongle_evt e = { .type = EVT_ACK_DELIVERED, .pipe = pipe,
				.data = { (uint8_t)atomic_get(&ack_armed_id) } };

	(void)k_msgq_put(&evt_q, &e, K_NO_WAIT);
}
#endif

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

void tx_queue_push(const uint8_t *data, uint8_t len)
{
	if (tx_queue_count >= TX_QUEUE_DEPTH || len > sizeof(tx_queue[0].data)) {
		LOG_WRN("Downlink queue full, frame dropped");
		return;
	}
	tx_queue[tx_queue_count].len = len;
	memcpy(tx_queue[tx_queue_count].data, data, len);
	tx_queue_count++;
}

/* ---- reliable §6 control-relay downlink queue ------------------------------- *
 * Node-addressed control frames go out ACK'd (window_tx_uni) so a lost downlink
 * is HW-retransmitted by ESB instead of being dropped like the broadcast beacon
 * path. Kept separate from tx_queue: the beacon/pairing frames must stay no-ACK
 * broadcasts, while these are unicast to a bonded pipe. */
/* Windows a lost downlink is retried across before giving up (the host still
 * has its own read retry beyond this). Each retry lands in a later beacon window
 * — a different TDMA phase — so a node that was deaf (mid-uplink) this window is
 * very likely reachable next window, where ESB's intra-window ARC alone was not
 * enough. ~5 windows x 32 ms hop dwell stays well inside a host read timeout. */
#define CTRL_DL_MAX_TRIES 5

struct ctrl_dl_frame {
	uint8_t pipe;
	uint8_t len;
	uint8_t tries;
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
	uint8_t id;  /* names the frame across queue compaction */
	bool sent;   /* went out at least once (ACK payload or beacon window) */
	bool by_ack; /* the PHY says an ACK payload took it: not re-armed until
		      * the next beacon window */
#endif
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	uint32_t stamp; /* queued, for leg DONGLE_DOWN */
#endif
	uint8_t data[REMAPPR_RADIO_PKT_MAX];
};

static struct ctrl_dl_frame ctrl_dl_queue[TX_QUEUE_DEPTH];
static uint8_t ctrl_dl_count;

#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
/* Link speed plan S1: the queue head also waits as an ESB ACK payload, so it
 * reaches its node on that node's next uplink instead of the next beacon (up to
 * 32 ms away). The PHY holds one payload at a time; ack_armed_id (defined with
 * the IRQ callback above) names the frame armed, 0 = none. A beacon window
 * re-inits the radio, which drops the armed payload, so the head is re-armed
 * after it.
 *
 * The PHY's "delivered" means the payload went out in an ACK and the node then
 * sent a new frame; if the node missed every ACK carrying it and gave up, that
 * still reads as delivered (HW: ~1% of requests). So a delivered frame is only
 * marked (by_ack) and not armed again for now: it stays queued until the node's
 * reply on that pipe proves it arrived (the host keeps one request in flight
 * per node, so a reply retires the oldest frame sent to that pipe). After each
 * beacon window an unanswered frame counts as unconfirmed and is armed again;
 * a node that did take it drops each copy as a replay. The beacon window itself
 * sends only frames no ACK payload took yet: the fallback for a node that is
 * not transmitting. */
static uint8_t ctrl_dl_next_id;

/* When each pipe was last heard (us, now_us64 low bits). A node heard within
 * the last TDMA period is transmitting (polling, typing): its next uplink
 * collects the ACK payload, and the beacon window must not unicast to it. ESB
 * takes any CRC-good frame on its address as the ACK, so a window frame and
 * the node's own uplink crossing on air each "ACK" the other: the node drops
 * its reply as delivered and the hub drops its request (HW: ~0.5% of relayed
 * requests while polling). */
static uint32_t ctrl_dl_heard_us[REMAPPR_RADIO_MAX_DEVICES + 1];

static void ctrl_dl_arm(void)
{
	if (atomic_get(&ack_armed_id) != 0 || ctrl_dl_count == 0U ||
	    ctrl_dl_queue[0].by_ack) {
		return;
	}
	/* Only the head: frames to one pipe must arrive in order (see the beacon
	 * window), and the head is the oldest of every pipe. The id is set first so
	 * a delivery that lands at once still names it. */
	atomic_set(&ack_armed_id, ctrl_dl_queue[0].id);
	if (remappr_phy_hub.ack_put(ctrl_dl_queue[0].pipe, ctrl_dl_queue[0].data,
				    ctrl_dl_queue[0].len) != 0) {
		atomic_clear(&ack_armed_id); /* busy or stale pipe: next arm point retries */
		return;
	}
	ctrl_dl_queue[0].sent = true;
}

/* Frame @p id went out in an ACK payload (the PHY's verdict): mark it, so it is
 * not armed again, and count its downlink leg. It stays for the fallback. The
 * PHY is free again either way, so arm the next frame. */
static void ctrl_dl_delivered(uint8_t id)
{
	if (id == 0U) {
		return;
	}
	(void)atomic_cas(&ack_armed_id, id, 0); /* if it was armed, the PHY holds nothing now */
	for (uint8_t i = 0; i < ctrl_dl_count; i++) {
		if (ctrl_dl_queue[i].id == id && !ctrl_dl_queue[i].by_ack) {
			ctrl_dl_queue[i].by_ack = true;
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
			remappr_relay_timing_end(REMAPPR_RELAY_LEG_DONGLE_DOWN,
						 ctrl_dl_queue[i].stamp);
			ctrl_dl_queue[i].stamp = 0U; /* counted once */
#endif
			break;
		}
	}
	ctrl_dl_arm(); /* a stale payload (its frame answered) frees the PHY too */
}

/* The node on @p pipe answered: the oldest frame sent to it arrived. Drop it
 * and arm the next. */
static void ctrl_dl_answered(uint8_t pipe)
{
	for (uint8_t i = 0; i < ctrl_dl_count; i++) {
		if (ctrl_dl_queue[i].pipe != pipe || !ctrl_dl_queue[i].sent) {
			continue;
		}
		/* Still armed: leave it in the PHY. Its next ACK carries one more
		 * copy, which the node drops as a replay; flushing it would suspend
		 * the radio under the node's polls. Its delivery then names a frame
		 * that is gone (no-op), and only then is the next frame armed. */
		memmove(&ctrl_dl_queue[i], &ctrl_dl_queue[i + 1U],
			(size_t)(ctrl_dl_count - i - 1U) * sizeof(ctrl_dl_queue[0]));
		ctrl_dl_count--;
		break;
	}
	ctrl_dl_arm();
}
#endif

void ctrl_dl_push(uint8_t pipe, const uint8_t *data, uint8_t len)
{
	if (ctrl_dl_count >= TX_QUEUE_DEPTH ||
	    len > sizeof(ctrl_dl_queue[0].data)) {
		LOG_WRN("Control downlink queue full, frame dropped");
		return;
	}
	ctrl_dl_queue[ctrl_dl_count].pipe = pipe;
	ctrl_dl_queue[ctrl_dl_count].len = len;
	ctrl_dl_queue[ctrl_dl_count].tries = 0;
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	ctrl_dl_queue[ctrl_dl_count].stamp = remappr_relay_timing_stamp();
#endif
	memcpy(ctrl_dl_queue[ctrl_dl_count].data, data, len);
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
	ctrl_dl_next_id = (uint8_t)(ctrl_dl_next_id + 1U) ? (uint8_t)(ctrl_dl_next_id + 1U) : 1U;
	ctrl_dl_queue[ctrl_dl_count].id = ctrl_dl_next_id;
	ctrl_dl_queue[ctrl_dl_count].sent = false;
	ctrl_dl_queue[ctrl_dl_count].by_ack = false;
#endif
	ctrl_dl_count++;
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
	ctrl_dl_arm();
#endif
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
/* active map (first 8, diverse spread); replacement pool (last 8, clear Wi-Fi
 * guard bands first). Mirrors the board overlays; nodes hunt the same list. */
static const uint8_t allowed_channels[] = REMAPPR_RADIO_CHANNEL_SEED_DEFAULT;
#endif


/* Owned here (the loop); shared with dongle_relay.c via dongle_internal.h. */
struct remappr_hub hub; /* zero-initialized per radio_crypto.h rule */
static uint64_t epoch_base_us;
/* Current §16 dwell channel (set as beacon_window retunes). Read in the same
 * single-threaded loop by handle_event to attribute a clean RX to its channel
 * for the hop-map PER window — single byte, so no locking. */
static uint8_t cur_rx_channel;
static bool pair_open;
static uint64_t pair_deadline_us;
/* §17 PAIR_DONE replay grace (dongle_config_pair_done_replay_ms()): after
 * a bond the hub keeps the completed exchange so a node whose DONE was lost on
 * air — it keeps re-sending CONFIRM — gets the DONE replayed. Ended (and the
 * exchange + its LTK zeroized) at the deadline, or by any window transition. */
static bool pair_replay_armed;
static uint64_t pair_replay_deadline_us;

static uint64_t now_us64(void)
{
	return k_ticks_to_us_floor64(k_uptime_ticks());
}

/* ---- hub action fan-out --------------------------------------------------------- */

static void submit_warn(const char *what, int err)
{
	/* -ENOTCONN: the gamepad interface is off the bus (no joystick online). */
	if (err != 0 && err != -EAGAIN && err != -ENOTCONN) {
		LOG_WRN("%s submit failed (%d)", what, err);
	}
}

/* Glue-side half of a window close (state + LED). The hub half is
 * remappr_hub_pair_window(false), which also resets the pairing FSM. */
static void pair_window_ui_closed(void)
{
	pair_open = false;
	remappr_status_led_pairing(false);
	LOG_INF("Pairing window closed");
}

/* Open/close the §17 pairing/TOFU window and reflect it on the LED + deadline.
 * Single owner of the pair-window state (pair_open / pair_deadline_us), driven by
 * the physical button (EVT_PAIR_BUTTON), the auto-close timeout, the bench
 * auto-rearm, AND the remote DONGLE-ns OPEN_PAIR_WINDOW verb (dongle_relay.c) —
 * hence non-static. @return the reserved pipe (>=0) on a successful open,
 * REMAPPR_RP_OK on close, or a negative RP code when open is refused (all 7
 * pipes bonded, §15). */
int dongle_pair_window_set(bool open)
{
	int ret = remappr_hub_pair_window(&hub, open);

	/* Either transition resets the hub's pairing FSM — including a completed
	 * exchange held for PAIR_DONE replay — so that grace is over. */
	pair_replay_armed = false;
	if (open) {
		if (ret < 0) {
			LOG_WRN("Pairing window refused (%d)", ret);
			return ret;
		}
		pair_open = true;
		pair_deadline_us = now_us64() +
				   (uint64_t)dongle_config_pair_window_ms() * 1000U;
		remappr_status_led_pairing(true);
		LOG_INF("Pairing window open (pipe %d reserved)", ret);
		return ret;
	}
	pair_window_ui_closed();
	return REMAPPR_RP_OK;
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
		dongle_pair_window_set(true);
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
#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
	if (actions & REMAPPR_HUB_ACT_GAMEPAD) {
		submit_warn("gamepad", remappr_dongle_usb_gamepad(out->gamepad));
	}
#endif
	if (actions & REMAPPR_HUB_ACT_TX) {
		tx_queue_push(out->tx, out->tx_len);
	}
	if (actions & REMAPPR_HUB_ACT_BOND_STORE) {
		int err = remappr_dongle_bonds_store(out->bond);

		/* A new bond on the pipe: the UID kept for its old node is stale.
		 * The hub cleared its copy; the node is asked again once secured. */
		(void)remappr_dongle_bonds_delete_uid(out->bond->pipe);

		if (err) {
			LOG_ERR("Bond store failed (%d)", err);
		} else {
			remappr_status_led_bonded();
			LOG_INF("Device type %u bonded on pipe %u",
				out->bond->device_type, out->bond->pipe);
		}
		/* The persisted copy is written: wipe the hub's hand-off copy of the
		 * LTK (the live one stays in the pipe table). */
		remappr_crypto_zeroize(hub.bond_out.ltk, sizeof(hub.bond_out.ltk));
		/* One pairing per button press (§17): the hub already shut the window
		 * itself. Mirror that in the glue only — remappr_hub_pair_window(false)
		 * would also reset the completed exchange, and a node whose PAIR_DONE
		 * is lost could then never get it replayed (it re-sends CONFIRM forever,
		 * stuck in WAIT_DONE). beacon_window ends the replay grace; the bench
		 * auto-rearm waits for it too (a re-open would reset the exchange). */
		pair_window_ui_closed();
		pair_replay_armed = true;
		pair_replay_deadline_us = now_us64() +
			(uint64_t)dongle_config_pair_done_replay_ms() * 1000U;
	}
	if (actions & REMAPPR_HUB_ACT_CTRL_RX) {
#if defined(CONFIG_REMAPPR_CONTROL_USB)
		/* RUCP §6 reply leg: a node answered a relayed request. Match it to
		 * a pending entry (keyed on the pipe's short-id + the cleartext UCH
		 * request_id) and forward the verbatim 0xE2 frame to the host, or
		 * keep it when the dongle asked itself. An unsolicited/late reply has
		 * no pending entry and is dropped. */
		uint8_t origin = REMAPPR_ORIGIN_USB;

		if (remappr_hub_match_reply(&hub, out->ctrl, out->ctrl_len,
					    out->ctrl_pipe, &origin) != REMAPPR_RP_OK) {
			LOG_DBG("Unsolicited control reply (%u B) from pipe %u dropped",
				out->ctrl_len, out->ctrl_pipe);
		} else if (origin == REMAPPR_ORIGIN_SELF) {
			self_reply(out->ctrl, out->ctrl_len, out->ctrl_pipe);
		} else {
			(void)remappr_control_usb_send(out->ctrl, out->ctrl_len);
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

/* LD1 link indicator: solid while any bonded node is radio-LIVE (§15 failsafe),
 * blinking otherwise. Reads liveness, NOT session_up — the latter is deliberately
 * kept across a failsafe flap (see hub_teardown_pipe_session) so it would leave
 * the LED solid after a node goes silent/off. failsafe.roster matches the §5.9
 * directory's "online" bit (the connectivity horizon, not the ~100 ms HID
 * all-keys-up mask that flaps on ordinary RF loss), so the LED reflects
 * reality without flicker. Cheap to recompute each beacon. */
static void update_link_led(void)
{
	remappr_status_led_link(hub.failsafe.roster != 0U);
}

#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
/* The gamepad interface follows the roster-live joysticks (same horizon as the
 * LED and the §5.9 "online" bit, so ordinary RF loss does not flap it). */
static void update_gamepad_present(void)
{
	bool present = false;

	for (uint8_t p = 1U; p <= REMAPPR_RADIO_MAX_DEVICES; p++) {
		present |= (hub.failsafe.roster & BIT(p)) != 0U &&
			   hub.pipe[p].device_type == REMAPPR_RADIO_DEV_JOYSTICK;
	}
	remappr_dongle_usb_set_gamepad_present(present);
}
#endif

/* The RUCP §6 control relay (host_send_reply / serve_dongle_ns / relay_to_node
 * / host_control_in / host_control_poll / expire_pending) lives in
 * dongle_relay.c — CONFIG_REMAPPR_CONTROL_USB. */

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

	cur_rx_channel = channel; /* §16 PER: attribute the next RX to this channel */

	/* §16 radio cadence: each PTX→PRX beacon flip is a full ESB re-init, so
	 * flipping every 8 ms period deafens the PRX (HW-confirmed). The channel
	 * dwells for REMAPPR_RADIO_HOP_PERIODS periods (the device predicts the
	 * same schedule); beacon once per dwell — at its first period — and then
	 * just HOLD that channel in PRX for the rest of the dwell. The device
	 * transmits its uplinks on the same dwell channel, so they are received
	 * without any per-period re-tune. */
	if ((period_num % REMAPPR_RADIO_HOP_PERIODS) == 0U) {
		/* A planned channel change moves a slot now and then; this beacon
		 * (still on this dwell's channel) carries the new map. */
		dongle_channels_tick(period_num);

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

			/* §6 control-relay downlinks: unicast + HW-ACK'd so ESB
			 * retransmits a lost one within the window (the node is
			 * PRX on its bonded pipe here). A frame the node never
			 * ACKs (it was mid-uplink / deaf this whole window) is
			 * kept and retried in a later window — a different TDMA
			 * phase — up to CTRL_DL_MAX_TRIES. Survivors compact to
			 * the front (kept <= i, so the in-place move is safe).
			 *
			 * Per-pipe ORDER is preserved: once a frame to a pipe
			 * misses its ACK, the later frames to that pipe are held
			 * (not sent, tries untouched) for the next window. Each
			 * is sealed with the next session counter, and the node
			 * only accepts strictly increasing counters — a retry
			 * landing after a newer frame fails its MIC (and counts
			 * toward the §17 abuse limit). Holding also spares the
			 * window a retransmit span per frame to a deaf node. */
			uint8_t kept = 0;
			uint8_t held = 0; /* bit P = pipe P missed an ACK this window */

			for (uint8_t i = 0; i < ctrl_dl_count; i++) {
				uint8_t pbit = (uint8_t)BIT(ctrl_dl_queue[i].pipe);
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
				/* An ACK payload already took it: kept for its reply and
				 * armed again below, but not sent here. A node with an
				 * exchange open polls and is mostly deaf to the window,
				 * so ESB retransmits would only keep the hub deaf to the
				 * node's own reply retries. */
				if (ctrl_dl_queue[i].by_ack) {
					if (kept != i) {
						ctrl_dl_queue[kept] = ctrl_dl_queue[i];
					}
					kept++;
					continue;
				}
#endif
				bool hold = (held & pbit) != 0U;
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
				/* Transmitting node: the ACK payload reaches it (see
				 * ctrl_dl_heard_us). Held like a missed ACK. */
				hold = hold || ((uint32_t)now -
						ctrl_dl_heard_us[ctrl_dl_queue[i].pipe]) <
						       period_us;
#endif
				int r = hold ? -EAGAIN :
					remappr_phy_hub.window_tx_uni(
						ctrl_dl_queue[i].pipe,
						ctrl_dl_queue[i].data,
						ctrl_dl_queue[i].len);

#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
				ctrl_dl_queue[i].sent |= !hold;
#endif
				if (r == REMAPPR_PHY_TX_ACKED) {
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
					remappr_relay_timing_end( /* 0 once counted */
						REMAPPR_RELAY_LEG_DONGLE_DOWN,
						ctrl_dl_queue[i].stamp);
#endif
					continue; /* delivered — drop it */
				}
				held |= pbit;
				if (hold || ++ctrl_dl_queue[i].tries < CTRL_DL_MAX_TRIES) {
					if (kept != i) {
						ctrl_dl_queue[kept] =
							ctrl_dl_queue[i];
					}
					kept++;
				}
			}
			ctrl_dl_count = kept;

			if (remappr_phy_hub.window_end() != 0) {
				LOG_ERR("RX resume failed");
			}
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
			/* window_begin's re-init dropped the armed payload, and an
			 * unanswered frame may never have reached its node. */
			atomic_clear(&ack_armed_id);
			for (uint8_t i = 0; i < ctrl_dl_count; i++) {
				ctrl_dl_queue[i].by_ack = false;
			}
			ctrl_dl_arm();
#endif
		}
	}

	/* Failsafe + housekeeping ride every period, beacon or not. */
	int actions = remappr_hub_tick(&hub, (uint32_t)now, &out);

	execute_actions(actions, &out);

	/* Re-submit any HID report a slow/absent host reader left latched. */
	remappr_dongle_usb_flush();

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Expire relayed control requests a node never answered (§10). */
	expire_pending(k_uptime_get_32());
#endif

	if (pair_open && now >= pair_deadline_us) {
		dongle_pair_window_set(false);
		auto_pair_rearm();
	}

	if (pair_replay_armed && now >= pair_replay_deadline_us) {
		/* PAIR_DONE replay grace over: end the completed exchange (the hub
		 * zeroizes its LTK). The window is already shut (glue state + LED
		 * too), so only the hub FSM resets. Then the bench auto-rearm,
		 * deferred until now. */
		pair_replay_armed = false;
		(void)remappr_hub_pair_window(&hub, false);
		auto_pair_rearm();
	}

	update_link_led();
#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
	update_gamepad_present();
#endif
}

/* ---- event handling -------------------------------------------------------------- */

static void handle_event(const struct dongle_evt *evt)
{
	struct remappr_hub_out out;
	uint64_t now = now_us64();

	switch (evt->type) {
	case EVT_RX: {
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
		if (evt->pipe < ARRAY_SIZE(ctrl_dl_heard_us)) {
			ctrl_dl_heard_us[evt->pipe] = (uint32_t)now;
		}
#endif
		int actions = remappr_hub_rx(&hub, evt->pipe, evt->data,
					     evt->len, k_uptime_get_32(),
					     (uint32_t)now, &out);

		if (actions < 0) {
			LOG_DBG("Frame from pipe %u rejected (%d)", evt->pipe,
				actions);
			return;
		}
		/* §16 PER: a clean bonded uplink proves cur_rx_channel is carrying
		 * traffic right now — an "ok" sample. The node reports the FAILS only
		 * its PTX can see (REMAPPR_RADIO_REPORT_CHAN_FAIL); together they give
		 * the chanmap a real per-channel error rate to swap bad channels on. */
		if (evt->pipe != REMAPPR_RADIO_PIPE_PAIRING) {
			(void)remappr_hub_channel_result(&hub, cur_rx_channel, true);
			/* §5.9 node directory: record this uplink's signal strength so
			 * LIST_NODES / GET_NODE_INFO report a real RSSI instead of the
			 * 0 = unknown default. hop_count has no source yet (relay
			 * telemetry is not implemented), so it is passed through
			 * unchanged rather than fabricated. Unbonded pipes are rejected
			 * by the setter, which is the intended no-op. */
			(void)remappr_hub_node_set_link(&hub, evt->pipe,
							hub.pipe[evt->pipe].hop_count,
							evt->rssi);
		}
		execute_actions(actions, &out);
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
		if (actions & REMAPPR_HUB_ACT_CTRL_RX) {
			/* The reply went to the host inside execute_actions. */
			remappr_relay_timing_end(REMAPPR_RELAY_LEG_DONGLE_UP,
						 evt->rx_stamp);
		}
#endif
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
		if (actions & REMAPPR_HUB_ACT_CTRL_RX) {
			ctrl_dl_answered(evt->pipe);
		}
#endif
		break;
	}
	case EVT_PAIR_BUTTON:
		dongle_pair_window_set(!pair_open);
		break;
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
	case EVT_ACK_DELIVERED:
		ctrl_dl_delivered(evt->data[0]); /* the id the IRQ captured */
		break;
#endif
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

/* Sleep until a radio/button event, an app-loop wake or @p timeout (the next
 * beacon), then handle one event and flush the HID queues. The wake comes from
 * a HID IN completion (usb.c) and from a host control request queued by
 * control_usb, so neither waits for the next beacon period. One event per
 * pass keeps the beacon check between events; with more queued, the wait
 * returns at once. Neither step blocks (submit timeout 0), so the queue drains
 * at the rate frames are decoded, not at the host's read rate. */
static void wait_and_handle(uint32_t timeout_us)
{
	remappr_app_loop_wait(&evt_q, timeout_us);

	struct dongle_evt evt;

	if (k_msgq_get(&evt_q, &evt, K_NO_WAIT) == 0) {
		handle_event(&evt);
	}
	/* A completion freed a buffer, or a report just queued behind a busy
	 * one: send the oldest waiting report of each interface now. */
	remappr_dongle_usb_flush();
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
	/* The hub copied the LTKs into its pipe table; this run loop never
	 * returns, so this frame would otherwise hold every LTK for good. */
	remappr_crypto_zeroize(bonds, sizeof(bonds));
	if (err != REMAPPR_RP_OK) {
		LOG_ERR("Hub init failed (%d)", err);
		return -EIO;
	}

	/* The hop map every node remembers, kept across our reboot. */
	dongle_channels_load();

	/* Pushed settings (TBL_DONGLE) over the Kconfig defaults; after the hub
	 * init, which would otherwise reset the failsafe horizons it sets. */
	(void)dongle_config_init();

	uint32_t period_us = remappr_tdma_period_us(&tdma_grid);

	epoch_base_us = now_us64();

	err = remappr_phy_hub.init(cfg.addr_base, prefixes,
				   remappr_hub_channel(&hub, 0),
				   radio_rx_cb);
	if (err) {
		return err;
	}
#if defined(CONFIG_REMAPPR_DONGLE_ACK_DOWNLINK)
	remappr_phy_hub.set_ack_cb(ack_delivered_cb);
#endif

	LOG_INF("Receiver up: %d bond(s), period %u us", bond_count, period_us);

	/* No-op in production; opens the pairing window at boot on bench builds. */
	auto_pair_rearm();

	uint64_t next_beacon = now_us64();

	const int wdt = remappr_watchdog_add("dongle loop");

	while (true) {
		remappr_watchdog_feed(wdt);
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

		wait_and_handle((uint32_t)(next_beacon - now));
	}

	return 0;
}
