/*
 * Radio coprocessor host link — SPI link v2 peripheral side (plan §14, M7.5c),
 * the MCU-agnostic CORE.
 *
 * The split-tier coprocessor is the SPI peripheral; the main MCU clocks the
 * bus. This bridge sits between the framed SPI link (M7.5a codec) and the local
 * 2.4 GHz link stack (the LOCAL radio_link service via remappr/radio.h — the
 * coprocessor runs the device-side core, §17 crypto and bonds itself, §13/§14):
 *
 *   main -> coprocessor    decode frame -> remappr_radio_* call
 *     SET_MODE_2G4           (already the active personality; logged)
 *     VERSION                reply with our supported range + caps
 *     GET_SHORT_ID           reply SHORT_ID — our assigned short-id (v3)
 *     GET_ERR_COUNTERS       reply ERR_COUNTERS — the §20 link counters (v3)
 *     SEND_INPUT             inject report into the local link core
 *     SEND_CTRL              dispatch the sealed §6 reply back to the dongle
 *     PAIR_START / _STOP     remappr_radio_pair()
 *     SET_RADIO_CONFIG       remappr_radio_apply_settings() — the main's
 *                            config carries them; re-sent each negotiation
 *     SESSION_RESUME         no-op (the local stack resumes from its stored
 *                            bond at init; logged)
 *
 *   coprocessor -> main    status the main MCU acts on
 *     RESET_NOTIFY           once at boot — tells the main to SESSION_RESUME
 *     LINK_CONNECTED/_LOST   tracks remappr_radio_ready() transitions
 *     CREDITS                periodic full-window advertisement (§14 flow ctrl)
 *
 * This file is the transport-agnostic core: the outbound queue, the inbound
 * decode/dispatch, DATA_READY, the status thread and the control-frame forward
 * hook. The SPI peripheral itself is driven by a swappable backend
 * (spi_host_backend.h) —
 * a portable Zephyr spi_transceive loop by default, or an nRF always-armed
 * nrfx_spis driver when REMAPPR_COPROC_SPIS_ALWAYS_ARMED=y. The core exchanges
 * frame bytes with whichever backend is linked through struct coproc_spis_core.
 *
 * Re-arm discipline (§16 reliability): the SPIS is deaf between transactions, so
 * the backend's arm path does the bare minimum and hands each raw frame to this
 * core's deliver_rx, which only filters NOP and queues a copy; all radio-core
 * work runs on rx_proc_thread. Dispatching inline would keep the peripheral
 * unarmed across a radio-core call — long enough for the master to clock a frame
 * into a deaf SPIS and lose it (relayed-read frag-drop).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "spi_host.h"
#include "spi_host_backend.h"

#include <app_version.h> /* GET_FW_VERSION */

#include <remappr/radio.h>
#include <remappr/hid_report.h> /* REMAPPR_KBD_NKRO_LEN: the whole keyboard frame (CAP_KBD_EXT) */
#include <remappr/radio_link.h> /* REMAPPR_LINK_CTRL_FIFO_DEPTH (credit sizing) */
#include <remappr/radio_proto.h>
#include <remappr/relay_timing.h> /* link speed plan S3 legs 2 + 4, logged */
#include <remappr/spi_link.h>
#include <remappr/status_led.h>

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/util.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_coproc_spi, CONFIG_REMAPPR_COPROC_LOG_LEVEL);

#define COPROC_NODE DT_NODELABEL(remappr_coproc)

static const struct gpio_dt_spec data_ready =
	GPIO_DT_SPEC_GET(COPROC_NODE, data_ready_gpios);

/* Periodic credit window advertised to the main MCU. Input is superseded by
 * newer state, so a small window is fine; control is rare and never dropped. */
#define CREDIT_INPUT_WINDOW CONFIG_REMAPPR_COPROC_CREDIT_INPUT_WINDOW
#define CREDIT_CTRL_WINDOW  CONFIG_REMAPPR_COPROC_CREDIT_CTRL_WINDOW
#define CREDIT_PERIOD_MS    CONFIG_REMAPPR_COPROC_CREDIT_PERIOD_MS

/* One refill must cover a whole §9.2 reply FRAG chain the link core can hold
 * (the in-flight ctrl_pend head + its REMAPPR_LINK_CTRL_FIFO_DEPTH tail), or
 * the main MCU stalls mid-chain waiting for the next refill. */
BUILD_ASSERT(CREDIT_CTRL_WINDOW >= REMAPPR_LINK_CTRL_FIFO_DEPTH + 1,
	     "REMAPPR_COPROC_CREDIT_CTRL_WINDOW must cover a full reply FRAG chain");

/* The linked SPIS transport backend (resolved at bring-up). */
static const struct coproc_spis_backend *g_backend;

/* ---- outbound frame queue (coprocessor -> main) -------------------------------- */

struct out_frame {
	uint8_t type;
	uint8_t flags;
	uint8_t len;
	/* Sized for a relayed §6 control frame (RX_FRAME = REPORT_CTRL byte + up to
	 * REMAPPR_RADIO_CTRL_MAX of 0xE2 frame); the status frames (credits, link
	 * state, version, error) all fit comfortably below this. */
	uint8_t pl[1 + REMAPPR_RADIO_CTRL_MAX];
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	uint32_t stamp; /* relayed request decrypted, for leg NODE_RX (0 = none) */
#endif
};

K_MSGQ_DEFINE(out_q, sizeof(struct out_frame), 8, 4);

static uint8_t tx_seq; /* radio->main sequence (backend arm-context owned) */
static uint32_t out_q_drops; /* frames enqueue() dropped on a full out_q */

static void enqueue_stamped(uint8_t type, uint8_t flags, const uint8_t *pl,
			    uint8_t len, uint32_t stamp)
{
	struct out_frame f = {.type = type, .flags = flags, .len = len};

#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	f.stamp = stamp;
#else
	ARG_UNUSED(stamp);
#endif

	if (len > sizeof(f.pl)) {
		return;
	}
	if (len != 0) {
		memcpy(f.pl, pl, len);
	}
	if (k_msgq_put(&out_q, &f, K_NO_WAIT) != 0) {
		/* Fills ~9 times a second whenever the main is not reading (the
		 * CREDITS refill alone), so rate-limit it and keep the count. */
		out_q_drops++;
		LOG_WRN_RATELIMIT("Outbound queue full, status frame dropped (%u so far)",
				  out_q_drops);
		return;
	}
	(void)gpio_pin_set_dt(&data_ready, 1); /* announce a pending frame */
	if (g_backend != NULL && g_backend->tx_notify != NULL) {
		g_backend->tx_notify(); /* wake an always-armed backend's tx path */
	}
}

static void enqueue(uint8_t type, uint8_t flags, const uint8_t *pl, uint8_t len)
{
	enqueue_stamped(type, flags, pl, len, 0U);
}

/* ---- inbound dispatch (main -> coprocessor) ------------------------------------ */

static void inject_input(const struct remappr_spi_link_frame *f)
{
	uint8_t report;

	if (f->len < 1) {
		return;
	}
	report = f->payload[0];

	switch (report) {
	case REMAPPR_RADIO_REPORT_KBD_STATE:
		if (f->len == 1 + REMAPPR_RADIO_KBD_PAYLOAD) {
			(void)remappr_radio_submit_nkro(&f->payload[1]);
		} else if (f->len == 1 + REMAPPR_KBD_NKRO_LEN) {
			/* CAP_KBD_EXT: the whole report; usages past 0x77 ride KBD_EXT. */
			(void)remappr_radio_submit_nkro(&f->payload[1]);
			(void)remappr_radio_submit_kbd_ext(
				&f->payload[1 + REMAPPR_RADIO_KBD_PAYLOAD]);
		}
		break;
	case REMAPPR_RADIO_REPORT_MOUSE:
		if (f->len == 1 + REMAPPR_RADIO_MOUSE_PAYLOAD) {
			struct remappr_radio_mouse m;

			if (remappr_radio_mouse_decode(&f->payload[1], &m) ==
			    REMAPPR_RP_OK) {
				(void)remappr_radio_input_mouse(&m);
			}
		}
		break;
	case REMAPPR_RADIO_REPORT_CONSUMER:
		if (f->len == 1 + REMAPPR_RADIO_CONSUMER_PAYLOAD) {
			uint16_t usage = (uint16_t)f->payload[1] |
					 ((uint16_t)f->payload[2] << 8);

			(void)remappr_radio_input_consumer(usage);
		}
		break;
	case REMAPPR_RADIO_REPORT_SYSTEM:
		if (f->len == 1 + REMAPPR_RADIO_SYSTEM_PAYLOAD) {
			(void)remappr_radio_input_system(f->payload[1]);
		}
		break;
	default:
		LOG_DBG("Unknown SEND_INPUT report 0x%02x", report);
		break;
	}
}

static void handle_rx(const struct remappr_spi_link_frame *f)
{
	/* An `activity` status LED (if the board declares one) flickers with the
	 * frames from the main MCU: the SPI link is exchanging, not just up. */
	remappr_status_led_activity();
	if (!remappr_spi_link_is_m2r(f->type) &&
	    f->type != REMAPPR_SPI_LINK_VERSION) {
		LOG_WRN("Unexpected opcode 0x%02x from main", f->type);
		return;
	}

	switch (f->type) {
	case REMAPPR_SPI_LINK_VERSION: {
		/* Advertise CAP_READBACK so a v3 main enables the read-back verbs,
		 * and CAP_RADIO_CONFIG so it sends its config's radio settings; an
		 * old main ANDs them away and never issues those verbs. */
		static const struct remappr_spi_link_version v = {
			.min = REMAPPR_SPI_LINK_VERSION_MIN,
			.max = REMAPPR_SPI_LINK_VERSION_MAX,
			.caps = REMAPPR_SPI_LINK_CAP_READBACK |
				REMAPPR_SPI_LINK_CAP_RADIO_CONFIG |
				REMAPPR_SPI_LINK_CAP_KBD_EXT |
				REMAPPR_SPI_LINK_CAP_FW_VERSION |
				(IS_ENABLED(CONFIG_REMAPPR_COPROC_SPIS_ALWAYS_ARMED)
					 ? REMAPPR_SPI_LINK_CAP_ARMED_RX
					 : 0U),
		};
		uint8_t vpl[REMAPPR_SPI_LINK_VERSION_PL_LEN];

		remappr_spi_link_put_version(vpl, &v);
		enqueue(REMAPPR_SPI_LINK_VERSION, 0, vpl, sizeof(vpl));
		break;
	}
	case REMAPPR_SPI_LINK_SET_MODE:
		if (f->len >= 1 && f->payload[0] != REMAPPR_SPI_LINK_MODE_2G4) {
			uint8_t err = REMAPPR_SPI_LINK_ERR_BAD_MODE;

			LOG_WRN("SET_MODE %u unsupported in 2G4 personality",
				f->payload[0]);
			enqueue(REMAPPR_SPI_LINK_ERROR, 0, &err, 1);
		}
		break;
	case REMAPPR_SPI_LINK_SEND_INPUT:
		inject_input(f);
		break;
	case REMAPPR_SPI_LINK_SEND_CTRL:
		/* The main MCU's dispatched §6 reply (payload[0] = REPORT_CTRL,
		 * payload[1..] = the plaintext 0xE2 frame). Hand it to the local link
		 * core, which seals it and stages it in the input-owner slot back to
		 * the dongle (RUCP §6 split-tier reply leg). */
		if (f->len >= 2 && f->payload[0] == REMAPPR_RADIO_REPORT_CTRL) {
			(void)remappr_radio_send_ctrl_reply(&f->payload[1],
							    f->len - 1);
		} else {
			LOG_WRN("SEND_CTRL without a CTRL body (len %u)", f->len);
		}
		break;
	case REMAPPR_SPI_LINK_PAIR_START:
		(void)remappr_radio_pair(true);
		break;
	case REMAPPR_SPI_LINK_PAIR_STOP:
		(void)remappr_radio_pair(false);
		break;
	case REMAPPR_SPI_LINK_UNPAIR:
		/* P1: forget the bond (this coprocessor owns it) and re-arm so the
		 * next PAIR_OPEN beacon bonds the node to a replacement dongle. */
		(void)remappr_radio_unpair();
		break;
	case REMAPPR_SPI_LINK_SET_ROLE:
		/* §5 live role from the main MCU: this coprocessor owns the link,
		 * so apply it here — queues a REPORT_ROLE uplink to the dongle. */
		if (f->len >= 1) {
			(void)remappr_radio_set_role(f->payload[0]);
		}
		break;
	case REMAPPR_SPI_LINK_SET_RADIO_CONFIG: {
		/* The radio settings of the main MCU's config (TBL_RADIO). This
		 * coprocessor keeps no config of its own: the main re-sends them
		 * after every negotiation, so a reset here comes back on defaults
		 * only until the handshake completes. */
		struct remappr_radio_settings rs;

		if (!remappr_radio_settings_get(f->payload, f->len, &rs)) {
			LOG_WRN("SET_RADIO_CONFIG rejected (len %u)", f->len);
			break;
		}
		(void)remappr_radio_apply_settings(&rs);
		break;
	}
	case REMAPPR_SPI_LINK_SESSION_RESUME:
		/* The local stack already resumed from its stored bond at init. */
		LOG_INF("SESSION_RESUME (local stack resumes from bond)");
		break;
	case REMAPPR_SPI_LINK_GET_STATUS:
		enqueue(remappr_radio_ready() ? REMAPPR_SPI_LINK_LINK_CONNECTED
					      : REMAPPR_SPI_LINK_LINK_LOST,
			0, NULL, 0);
		break;
	case REMAPPR_SPI_LINK_GET_FW_VERSION: {
		/* Firmware update plan, phase 1a: the main reports it in FW_GET_INFO. */
		const uint8_t pl[3] = {APP_VERSION_MAJOR, APP_VERSION_MINOR, APP_PATCHLEVEL};

		enqueue(REMAPPR_SPI_LINK_FW_VERSION, 0, pl, sizeof(pl));
		break;
	}
	case REMAPPR_SPI_LINK_GET_SHORT_ID: {
		/* v3 read-back: this coprocessor owns the bond, so answer with our
		 * assigned short-id (0 = unassigned). Payload built inline like the
		 * VERSION/CREDITS replies — enqueue() carries payload, not a frame. */
		uint8_t pl[REMAPPR_SPI_LINK_SHORT_ID_PL_LEN];

		remappr_spi_link_put_short_id(pl, remappr_radio_self_short_id());
		enqueue(REMAPPR_SPI_LINK_SHORT_ID, 0, pl, sizeof(pl));
		break;
	}
	case REMAPPR_SPI_LINK_GET_ERR_COUNTERS: {
		/* v3 read-back: the §20 link counters live here on the coprocessor. */
		struct remappr_spi_link_err_counters ec = {0};
		uint8_t pl[REMAPPR_SPI_LINK_ERR_COUNTERS_PL_LEN];

		(void)remappr_radio_error_counters(&ec.mic_fail, &ec.tx_chan_fail,
						   &ec.link_resync);
		remappr_spi_link_put_err_counters(pl, &ec);
		enqueue(REMAPPR_SPI_LINK_ERR_COUNTERS, 0, pl, sizeof(pl));
		break;
	}
	case REMAPPR_SPI_LINK_SLEEP:
	case REMAPPR_SPI_LINK_WAKE:
	case REMAPPR_SPI_LINK_FW_BEGIN:
	case REMAPPR_SPI_LINK_FW_CHUNK:
	case REMAPPR_SPI_LINK_FW_GET_OFFSET:
	case REMAPPR_SPI_LINK_FW_VERIFY:
	case REMAPPR_SPI_LINK_FW_ABORT:
		LOG_DBG("Opcode 0x%02x not yet implemented", f->type);
		break;
	default:
		break;
	}
}

/* ---- SPI transport core ops (called by the linked backend) --------------------- */

/* Largest main->coprocessor payload this build acts on: SEND_CTRL (REPORT_CTRL
 * byte + a REMAPPR_RADIO_CTRL_MAX relay frame). Every other implemented verb is
 * smaller; the FW_* image-bridging verbs (§22) are not implemented yet — raise
 * this with them. */
#define RX_PL_MAX (1U + REMAPPR_RADIO_CTRL_MAX)

/* One inbound frame handed from the backend's arm path to the dispatch thread,
 * decoded (and CRC-checked) exactly once there: the header fields plus an OWNED
 * copy of the payload — the decoded view aliased the backend's rx buffer, which
 * the arm path overwrites on the very next transaction. ~70 B per slot instead
 * of a whole 135-byte raw transfer, and no second CRC pass on the thread. */
struct rx_frame {
	uint8_t type;
	uint8_t seq;
	uint8_t flags;
	uint8_t len;
	uint8_t pl[RX_PL_MAX];
};

K_MSGQ_DEFINE(rx_q, sizeof(struct rx_frame), 8, 1);

/* Stage the next outbound frame for the backend to present. ISR-safe (out_q is
 * read with K_NO_WAIT; the nrfx backend calls this from its completion ISR).
 * Drives DATA_READY: asserted while a real frame is staged, dropped once the
 * queue is idle. */
static size_t core_next_tx(uint8_t *tx, size_t cap)
{
	struct out_frame f;

#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	/* Both backends stage the next frame once the transaction that clocked the
	 * previous one is done, so a stamped frame staged last time is out now.
	 * (An nrfx arm that failed re-presents it without calling here; that rare
	 * case counts one transaction late.) */
	static uint32_t staged_stamp;

	remappr_relay_timing_end(REMAPPR_RELAY_LEG_NODE_RX, staged_stamp);
	staged_stamp = 0U;
#endif

	/* NOP-pad the whole buffer first so a short frame never leaks stale
	 * trailing bytes onto the wire; a real frame is encoded over the front. */
	memset(tx, REMAPPR_SPI_LINK_NOP, cap);

	if (k_msgq_get(&out_q, &f, K_NO_WAIT) == 0) {
		int enc = remappr_spi_link_encode(tx, cap, f.type, tx_seq++,
						  f.flags, f.pl, f.len);
		if (enc > 0) {
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
			staged_stamp = f.stamp;
#endif
			/* A real frame is staged — hold DATA_READY asserted so the
			 * main MCU clocks it out. */
			(void)gpio_pin_set_dt(&data_ready, 1);
			return (size_t)enc;
		}
	}
	/* Nothing to send (or an encode error) — idle the bus and drop DATA_READY. */
	(void)gpio_pin_set_dt(&data_ready, 0);
	return 0;
}

/* Deliver a completed transaction's raw RX bytes. May be called from ISR
 * context (the nrfx backend re-arms in its completion ISR): decode once to
 * filter NOP/garbage, copy the decoded frame into the dispatch queue and
 * return — all radio-core work runs on rx_proc_thread. */
static void core_deliver_rx(const uint8_t *rx, size_t len)
{
	struct remappr_spi_link_frame in;
	struct rx_frame r;

	if (remappr_spi_link_decode(rx, len, &in) <= 0 ||
	    in.type == REMAPPR_SPI_LINK_NOP) {
		return;
	}
	if (in.len > sizeof(r.pl)) {
		LOG_WRN("RX frame 0x%02x too large (%u B), dropped", in.type, in.len);
		return;
	}
	r.type = in.type;
	r.seq = in.seq;
	r.flags = in.flags;
	r.len = (uint8_t)in.len;
	if (in.len != 0U) {
		memcpy(r.pl, in.payload, in.len);
	}
	if (k_msgq_put(&rx_q, &r, K_NO_WAIT) != 0) {
		LOG_WRN("RX dispatch queue full, frame dropped");
	}
}

static const struct coproc_spis_core core_ops = {
	.next_tx = core_next_tx,
	.deliver_rx = core_deliver_rx,
};

/* Dispatch thread: rebuild the frame view over our own copy (payload aliases
 * r.pl) and run the frame handler, which may block/yield in the radio core.
 * Kept off the backend's arm path so that work never widens the SPIS deaf
 * window. */
static void rx_proc_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	struct rx_frame r;

	while (true) {
		(void)k_msgq_get(&rx_q, &r, K_FOREVER);

		const struct remappr_spi_link_frame in = {
			.type = r.type,
			.seq = r.seq,
			.flags = r.flags,
			.len = r.len,
			.payload = (r.len != 0U) ? r.pl : NULL,
		};

		handle_rx(&in);
	}
}

K_THREAD_STACK_DEFINE(rx_proc_stack, CONFIG_REMAPPR_COPROC_SPIS_STACK_SIZE);
static struct k_thread rx_proc_thread;

/* ---- status loop (link state + periodic credits) ------------------------------- */

#if defined(CONFIG_REMAPPR_RELAY_TIMING)
/* The coprocessor serves no control verbs, so its relay legs go to the console:
 * one line per leg with samples, every RELAY_TIMING_LOG_MS, then cleared (a
 * window; sum windows for a longer run). */
#define RELAY_TIMING_LOG_MS 10000U

static void relay_timing_log(void)
{
	static uint32_t next_ms;
	const uint32_t ms = k_uptime_get_32();

	if ((int32_t)(ms - next_ms) < 0) {
		return;
	}
	next_ms = ms + RELAY_TIMING_LOG_MS;

	static const uint8_t legs[] = {REMAPPR_RELAY_LEG_NODE_RX, REMAPPR_RELAY_LEG_NODE_TX};
	BUILD_ASSERT(REMAPPR_LAT_BUCKETS == 12U, "the log line prints 12 buckets");

	for (size_t i = 0; i < ARRAY_SIZE(legs); i++) {
		struct remappr_relay_timing t;

		if (remappr_relay_timing_get(legs[i], &t, true) != 0 || t.n == 0U) {
			continue;
		}
		const uint16_t *h = t.hist.n;

		LOG_INF("relay leg %u: n=%u min=%u mean=%u max=%u us hist=%u,%u,%u,%u,%u,%u,"
			"%u,%u,%u,%u,%u,%u",
			legs[i], t.n, t.min_us, (uint32_t)(t.sum_us / t.n), t.max_us, h[0],
			h[1], h[2], h[3], h[4], h[5], h[6], h[7], h[8], h[9], h[10], h[11]);
	}

	/* The relay outcome counters (relay_stats.h order) next to the legs: where a
	 * lost request or reply went. Free-running; logged when they change. */
	static uint16_t last[REMAPPR_RELAY_STAT_COUNT];
	uint16_t st[REMAPPR_RELAY_STAT_COUNT];

	BUILD_ASSERT(REMAPPR_RELAY_STAT_COUNT == 16U, "the log line prints 16 counters");
	if (remappr_radio_relay_stats(st) == 0 && memcmp(st, last, sizeof(st)) != 0) {
		memcpy(last, st, sizeof(st));
		LOG_INF("relay stats: %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u", st[0],
			st[1], st[2], st[3], st[4], st[5], st[6], st[7], st[8], st[9], st[10],
			st[11], st[12], st[13], st[14], st[15]);
	}
}
#endif

static void status_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	bool last_ready = false;

	/* Announce our boot so the main MCU (re-)establishes the session. */
	enqueue(REMAPPR_SPI_LINK_RESET_NOTIFY, 0, NULL, 0);

	while (true) {
		bool ready = remappr_radio_ready();

		if (ready != last_ready) {
			enqueue(ready ? REMAPPR_SPI_LINK_LINK_CONNECTED
				      : REMAPPR_SPI_LINK_LINK_LOST,
				0, NULL, 0);
			/* The LINK status LED follows the same edge, so nothing
			 * else has to poll the radio for it. */
			remappr_status_led_link(ready);
			last_ready = ready;
		}

		/* Refill the main MCU's send window (it overwrites its mirror). */
		static const struct remappr_spi_link_credits window = {
			.avail = {
				[REMAPPR_SPI_LINK_CLASS_INPUT] = CREDIT_INPUT_WINDOW,
				[REMAPPR_SPI_LINK_CLASS_CTRL] = CREDIT_CTRL_WINDOW,
			},
		};
		uint8_t cpl[REMAPPR_SPI_LINK_CREDITS_PL_LEN];

		remappr_spi_link_put_credits(cpl, &window);
		enqueue(REMAPPR_SPI_LINK_CREDITS, 0, cpl, sizeof(cpl));

#if defined(CONFIG_REMAPPR_RELAY_TIMING)
		relay_timing_log();
#endif
		k_msleep(CREDIT_PERIOD_MS);
	}
}

K_THREAD_STACK_DEFINE(status_stack, CONFIG_REMAPPR_COPROC_STATUS_STACK_SIZE);
static struct k_thread status_thread;

/* ---- inbound control relay (radio -> main, RUCP §6 split tier) ------------------
 * The local link core decrypts app->node CTRL frames off the radio session; the
 * coprocessor runs no control dispatcher, so each frame is forwarded straight up
 * as RX_FRAME (payload[0] = REPORT_CTRL, payload[1..] = the plaintext 0xE2
 * frame). The main MCU dispatches it and returns the sealed reply as SEND_CTRL,
 * which handle_rx feeds back into remappr_radio_send_ctrl_reply() to TX to the
 * dongle. Pushed from the radio service thread via remappr_radio_set_ctrl_rx_cb
 * — enqueue() never blocks — so no thread polls a queue (and no 5 ms latency).
 */
static void ctrl_rx_forward(const uint8_t *frame, size_t len)
{
	uint8_t pl[1 + REMAPPR_RADIO_CTRL_MAX];

	if (len == 0U || len > REMAPPR_RADIO_CTRL_MAX) {
		return;
	}
	pl[0] = REMAPPR_RADIO_REPORT_CTRL;
	memcpy(&pl[1], frame, len);
	enqueue_stamped(REMAPPR_SPI_LINK_RX_FRAME, 0, pl, (uint8_t)(1U + len),
			remappr_relay_timing_stamp());
}

/* ---- bring-up ------------------------------------------------------------------ */

int remappr_coproc_spi_host_init(void)
{
	int err;

	if (!gpio_is_ready_dt(&data_ready)) {
		LOG_ERR("DATA_READY GPIO not ready");
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&data_ready, GPIO_OUTPUT_INACTIVE);
	if (err) {
		return err;
	}

	/* Resolve the transport backend early so enqueue()'s tx_notify is live
	 * before the status thread posts its first frame. */
	g_backend = coproc_spis_backend();

	/* Dispatch runs below the radio thread (preemptible), so frame handling
	 * yields to airtime and never holds up the backend's re-arm. */
	k_thread_create(&rx_proc_thread, rx_proc_stack,
			K_THREAD_STACK_SIZEOF(rx_proc_stack), rx_proc_thread_fn,
			NULL, NULL, NULL, K_PRIO_PREEMPT(6), 0, K_NO_WAIT);
	k_thread_name_set(&rx_proc_thread, "coproc_rx_proc");

	k_thread_create(&status_thread, status_stack,
			K_THREAD_STACK_SIZEOF(status_stack), status_thread_fn,
			NULL, NULL, NULL, K_PRIO_PREEMPT(7), 0, K_NO_WAIT);
	k_thread_name_set(&status_thread, "coproc_status");

	/* Relayed §6 requests: push-forward from the radio thread from now on, and
	 * flush any the link queued before this hook existed (boot window). */
	remappr_radio_set_ctrl_rx_cb(ctrl_rx_forward);

	uint8_t frame[REMAPPR_RADIO_CTRL_MAX];
	int n;

	while ((n = remappr_radio_poll_ctrl(frame, sizeof(frame))) > 0) {
		ctrl_rx_forward(frame, (size_t)n);
	}

	/* Bring up the SPIS hardware + arm the transport (Kconfig-selected backend). */
	err = g_backend->start(&core_ops);
	if (err) {
		LOG_ERR("SPIS backend '%s' start failed (%d)", g_backend->name,
			err);
		return err;
	}

	LOG_INF("SPI host link up (2.4G personality, SPIS backend: %s)",
		g_backend->name);
	return 0;
}
