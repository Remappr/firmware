/*
 * Remappr radio_link service — SPI backend (plan §13/§14, M7.5b): the split-tier
 * glue that drives the radio coprocessor over the framed SPI link v2.
 *
 * Unlike the LOCAL backend (phy_esb_dev.c), the device link core does NOT run
 * here. On the split tier the coprocessor owns the whole radio_link core, the
 * §17 crypto and the bonds (§13); this file is a thin shim that implements the
 * same remappr/radio.h output API by translating it into high-level SPI link
 * verbs — SET_MODE_2G4, SEND_INPUT, PAIR_START, SESSION_RESUME — and consuming
 * the coprocessor's status reports (LINK_CONNECTED, RESET_NOTIFY, CREDITS, …).
 *
 * Threading: the application threads call the output API and queue frames onto
 * the SPI bus under a mutex. A dedicated RX thread blocks on the DATA_READY
 * line (a GPIO IRQ gives a semaphore), clocks each pending frame out of the
 * coprocessor and dispatches it. The coprocessor recovers its own session from
 * the stored LTK after any reset, so a RESET_NOTIFY here just re-issues
 * SET_MODE_2G4 + SESSION_RESUME and the link returns within a few ms (§14).
 *
 * SPI transfer sizing is a bring-up compromise (like phy_esb_dev's PRX/PTX
 * flip): every transfer is a fixed REMAPPR_SPI_LINK_FRAME_MAX block, NOP-padded.
 * It wastes bus bytes but needs no length pre-exchange; revisit at the bench.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/radio.h>
#include <remappr/radio_proto.h>
#include <remappr/hid_report.h>
#include <remappr/spi_link.h>

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/atomic.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_radio_spi, CONFIG_REMAPPR_RADIO_LINK_SVC_LOG_LEVEL);

#define SPI_LINK_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_spi_link)
BUILD_ASSERT(DT_NODE_EXISTS(SPI_LINK_NODE),
	     "CONFIG_REMAPPR_RADIO_SPI needs a remappr,spi-link node in the board overlay");

#define SPI_OP (SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_OP_MODE_MASTER)

/* Inter-frame spacing for a burst of CTRL SEND_CTRL transactions (a §9.2 reply
 * FRAG chain), so the peripheral-side SPIS re-arms before the next master
 * transaction and no fragment is lost (see remappr_radio_send_ctrl_reply). */
/* Interim mitigation for the coprocessor's one-transceive-per-master-transaction
 * SPIS (the §16 bring-up compromise): the peripheral is deaf between a completed
 * transceive and the next arm, and its arm can be delayed by a radio-thread TX
 * (~1-5 ms). At 300 us the master out-ran the arm and dropped a middle SEND_CTRL
 * of a §9.2 reply chain — the coprocessor then sealed+TXed a SHORTER but
 * counter-consecutive chain, so the dongle accepted it with no replay gap and the
 * host saw a truncated read (HW: ~50% of relayed get-layout at 300 us; ~14% at
 * 3 ms; ~6% at 10 ms — dongle GET_DIAG confirmed the frags never reach it, not a
 * dongle-side loss). 3 ms trades a little reply latency (a multi-frame reply is
 * essentially just GET_KEY_LAYOUT) for far fewer drops; the host FRAG retry covers
 * the rest. The real fix is coprocessor-side (keep the SPIS always armed /
 * decouple RX from handle_rx), pending bench J-Link. */
#define REMAPPR_RADIO_SPI_CTRL_PACING_US 3000

/* If the CTRL send window is momentarily empty — a burst of reply fragments
 * (several rapid relayed reads) outran the coprocessor's periodic credit refill
 * — wait for the next refill rather than returning -EAGAIN. -EAGAIN makes
 * control_frag_send abort the FRAG chain mid-reply, dropping the remaining
 * fragments and truncating the relayed read. Bounded so a genuinely dead link
 * still fails (host retries) instead of hanging; each poll re-checks the mirror
 * the SPI RX thread refreshes from the coprocessor's CREDITS frame. */
#define REMAPPR_RADIO_SPI_CTRL_CREDIT_WAIT_US 150000
#define REMAPPR_RADIO_SPI_CTRL_CREDIT_POLL_US 2000

/* Wall-clock cadence for re-sending the version handshake while the link is
 * still unnegotiated (rx_thread_fn). A boot's fast init burst can miss the
 * coprocessor's SPIS arm window entirely; it then streams CREDITS every ~100 ms,
 * whose data-ready edges kept an idle-timeout-gated retry from advancing, so a
 * missed burst could leave the link unnegotiated indefinitely. Re-sending on a
 * fixed wall-clock interval instead fires regardless of that traffic. */
#define REMAPPR_RADIO_SPI_VERSION_RETRY_MS 240

/* Gap between the back-to-back SET_MODE and VERSION frames of one handshake
 * attempt. On the coprocessor's one-transceive-per-transaction SPIS the peripheral
 * is deaf for its re-arm window after each completed transfer; SET_MODE and VERSION
 * fired with no gap made the coprocessor consistently miss VERSION (a warm
 * coprocessor caught it only ~1/attempt, so a cold boot burnt ~all 40 burst
 * attempts / ~900 ms before one landed). Pacing them apart lets the SPIS re-arm
 * between the two so VERSION lands on the first attempt. Same rationale as
 * CTRL_PACING_US; this runs ONLY while unnegotiated, never on the steady-state
 * relay path. */
#define REMAPPR_RADIO_SPI_HANDSHAKE_PACING_US 3000

/* No trailing delay arg: that macro parameter is deprecated. Zephyr reads any
 * CS setup/hold delay from the DT node's spi-cs-*-delay-ns props, defaulting to
 * 0 — identical to the old explicit 0, which no overlay overrode. */
static const struct spi_dt_spec spi_bus =
	SPI_DT_SPEC_GET(SPI_LINK_NODE, SPI_OP);
static const struct gpio_dt_spec data_ready =
	GPIO_DT_SPEC_GET(SPI_LINK_NODE, data_ready_gpios);
static const struct gpio_dt_spec reset_line =
	GPIO_DT_SPEC_GET_OR(SPI_LINK_NODE, reset_gpios, {0});

/* ---- link state -------------------------------------------------------------- */

static atomic_t link_ready;       /* 1 once the coprocessor reports LINK_CONNECTED */
static atomic_t link_negotiated;  /* 1 once the version handshake succeeded */
static uint8_t tx_seq;            /* main->radio sequence counter (bus-mutex owned) */

/* Credits the coprocessor advertises for our uplink classes (§14 flow control). */
static struct remappr_spi_link_credits credits;

static struct k_mutex bus_lock;   /* serializes SPI transfers + tx_seq + credits */
static K_SEM_DEFINE(data_ready_sem, 0, 1);
static struct gpio_callback data_ready_cb;

/* Keyboard state, single-writer like hid/ble (caller thread owns it). */
static struct remappr_kbd_state kbd_state;

/* ---- v3 read-back (request/reply correlation) -------------------------------
 * The read-back verbs (GET_SHORT_ID / GET_ERR_COUNTERS) are request->reply: a
 * caller on the control path issues the verb and blocks until the rx thread
 * delivers the matching reply into a slot here. readback_lock keeps a single
 * read-back outstanding; readback_want tells the rx thread which reply opcode to
 * signal on. The whole path is gated on the negotiated caps bit — a v2
 * coprocessor never answers, so the getters keep returning their graceful
 * stubs (0 / -ENOTSUP) exactly as before the verbs existed. */
#define REMAPPR_RADIO_SPI_READBACK_MS 50

static K_MUTEX_DEFINE(readback_lock);
static K_SEM_DEFINE(readback_done, 0, 1);
static atomic_t readback_want;   /* reply opcode the caller awaits, 0 = idle */
static uint16_t negotiated_caps; /* VERSION caps AND, valid once link_negotiated */
static uint16_t readback_short_id;
static struct remappr_spi_link_err_counters readback_errc;

/* Inbound §6 control requests the coprocessor relayed off the radio session (an
 * RX_FRAME carrying a REPORT_CTRL body): staged here for control_poll() to drain
 * via remappr_radio_poll_ctrl(). Mirrors the LOCAL backend's ctrl_rx_q — the
 * coprocessor opened the frame, the main MCU dispatches it and seals the reply
 * back through remappr_radio_send_ctrl_reply(). */
struct spi_ctrl_rx {
	uint8_t len;
	uint8_t data[REMAPPR_RADIO_CTRL_MAX];
};
K_MSGQ_DEFINE(ctrl_rx_q, sizeof(struct spi_ctrl_rx), 4, 4);

/* ---- SPI transfer primitives ------------------------------------------------- */

/* Send one frame to the coprocessor. Caller holds bus_lock. */
static int spi_send(uint8_t type, uint8_t flags, const uint8_t *payload, size_t len)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	int n;

	memset(buf, REMAPPR_SPI_LINK_NOP, sizeof(buf));
	n = remappr_spi_link_encode(buf, sizeof(buf), type, tx_seq++, flags,
				    payload, len);
	if (n < 0) {
		return -EINVAL;
	}

	const struct spi_buf tx = {.buf = buf, .len = sizeof(buf)};
	const struct spi_buf_set tx_set = {.buffers = &tx, .count = 1};

	return spi_write_dt(&spi_bus, &tx_set);
}

/* Clock one frame out of the coprocessor into @p f (payload aliases @p buf). */
static int spi_recv(uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX],
		    struct remappr_spi_link_frame *f)
{
	const struct spi_buf rx = {.buf = buf, .len = REMAPPR_SPI_LINK_FRAME_MAX};
	const struct spi_buf_set rx_set = {.buffers = &rx, .count = 1};
	int err;

	err = spi_read_dt(&spi_bus, &rx_set);
	if (err) {
		return err;
	}
	return remappr_spi_link_decode(buf, REMAPPR_SPI_LINK_FRAME_MAX, f);
}

/* Encode-and-send a verb with no payload, under the bus lock. */
static int send_locked(uint8_t type, uint8_t flags, const uint8_t *pl, size_t len)
{
	int err;

	k_mutex_lock(&bus_lock, K_FOREVER);
	err = spi_send(type, flags, pl, len);
	k_mutex_unlock(&bus_lock);
	return err;
}

/* Re-issue the §14 mode-select + version handshake. Idempotent: the
 * coprocessor's VERSION reply sets link_negotiated from the rx thread. Used by
 * both the initial bring-up burst and the rx-thread retry. */
static void send_mode_version(void)
{
	const uint8_t mode = REMAPPR_SPI_LINK_MODE_2G4;
	/* caps u16 LE — advertise CAP_READBACK (fits the low byte). A v2
	 * coprocessor ignores caps and never sets it, so the AND drops it. */
	const uint8_t vpl[4] = {REMAPPR_SPI_LINK_VERSION_MIN,
				REMAPPR_SPI_LINK_VERSION_MAX,
				REMAPPR_SPI_LINK_CAP_READBACK, 0};

	(void)send_locked(REMAPPR_SPI_LINK_SET_MODE, 0, &mode, 1);
	k_usleep(REMAPPR_RADIO_SPI_HANDSHAKE_PACING_US);
	(void)send_locked(REMAPPR_SPI_LINK_VERSION, 0, vpl, sizeof(vpl));
}

/* ---- uplink input path (remappr/radio.h) ------------------------------------- */

/*
 * SEND_INPUT / SEND_CTRL payload convention (mirrored by the coprocessor's
 * SPI link service, M7.5c):
 *
 *   payload[0]   = report type (REMAPPR_RADIO_REPORT_*)
 *   payload[1..] = the typed report payload, in the radio_proto wire layout:
 *                  KBD_STATE -> 16 B NKRO, MOUSE -> 7 B (remappr_radio_mouse_
 *                  encode), CONSUMER -> 2 B LE usage, SYSTEM -> 1 B usage.
 *
 * The coprocessor feeds payload[1..] straight into remappr_link_input_*.
 */
static int send_input(uint8_t report_type, const uint8_t *body, size_t body_len)
{
	uint8_t pl[1 + REMAPPR_RADIO_KBD_PAYLOAD];
	int err;

	if (body_len > sizeof(pl) - 1) {
		return -EINVAL;
	}
	pl[0] = report_type;
	if (body_len != 0) {
		memcpy(&pl[1], body, body_len);
	}

	k_mutex_lock(&bus_lock, K_FOREVER);
	/* Input class is superseded by newer state: drop-oldest when out of
	 * credit rather than block (§14). We simply skip the send; the next
	 * full-state submit supersedes it. */
	if (!remappr_spi_link_credits_take(&credits, REMAPPR_SPI_LINK_CLASS_INPUT)) {
		k_mutex_unlock(&bus_lock);
		return -EAGAIN;
	}
	err = spi_send(REMAPPR_SPI_LINK_SEND_INPUT, 0, pl, 1 + body_len);
	k_mutex_unlock(&bus_lock);
	return err;
}

void remappr_radio_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd_state, usage, pressed);
}

void remappr_radio_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&kbd_state, modifiers);
}

int remappr_radio_submit(void)
{
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];

	(void)remappr_kbd_build_nkro(&kbd_state, nkro);
	(void)send_input(REMAPPR_RADIO_REPORT_KBD_STATE, nkro, sizeof(nkro));

	return remappr_radio_ready() ? 0 : -EAGAIN;
}

int remappr_radio_submit_nkro(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	(void)send_input(REMAPPR_RADIO_REPORT_KBD_STATE, nkro,
			 REMAPPR_RADIO_KBD_PAYLOAD);
	return remappr_radio_ready() ? 0 : -EAGAIN;
}

int remappr_radio_input_mouse(const struct remappr_radio_mouse *m)
{
	uint8_t body[REMAPPR_RADIO_MOUSE_PAYLOAD];

	if (remappr_radio_mouse_encode(m, body) != REMAPPR_RP_OK) {
		return -EINVAL;
	}
	return send_input(REMAPPR_RADIO_REPORT_MOUSE, body, sizeof(body));
}

int remappr_radio_input_consumer(uint16_t usage)
{
	uint8_t body[REMAPPR_RADIO_CONSUMER_PAYLOAD] = {
		(uint8_t)(usage & 0xFFU), (uint8_t)(usage >> 8),
	};

	return send_input(REMAPPR_RADIO_REPORT_CONSUMER, body, sizeof(body));
}

int remappr_radio_input_system(uint8_t usage)
{
	uint8_t body[REMAPPR_RADIO_SYSTEM_PAYLOAD] = {usage};

	return send_input(REMAPPR_RADIO_REPORT_SYSTEM, body, sizeof(body));
}

int remappr_radio_pair(bool arm)
{
	return send_locked(arm ? REMAPPR_SPI_LINK_PAIR_START
				: REMAPPR_SPI_LINK_PAIR_STOP, 0, NULL, 0);
}

int remappr_radio_unpair(void)
{
	/* The bond lives on the coprocessor (§14); relay the forget-and-re-arm
	 * command over SPI link v2. The coprocessor runs the unpair locally. */
	return send_locked(REMAPPR_SPI_LINK_UNPAIR, 0, NULL, 0);
}

int remappr_radio_set_role(uint8_t role)
{
	/* The link session lives on the coprocessor (§14); relay the §5 role
	 * byte over SPI link v2 and it queues the REPORT_ROLE uplink there. */
	return send_locked(REMAPPR_SPI_LINK_SET_ROLE, 0, &role, 1);
}

/* ---- control relay bridge (RUCP §6, split tier) -----------------------------
 * On this tier the coprocessor owns the link session, so it seals/opens the
 * CTRL frames. Both legs use the same payload convention as SEND_INPUT —
 * payload[0] = report type (REPORT_CTRL), payload[1..] = the frame body:
 *
 *   inbound  a relayed request the coprocessor decrypted and surfaced as an
 *            RX_FRAME (handle_frame) is staged in ctrl_rx_q; poll drains it.
 *   reply    the dispatcher's 0xE2 response ships to the coprocessor as a
 *            SEND_CTRL verb, which reseals + stages it back to the dongle.
 */
int remappr_radio_poll_ctrl(uint8_t *buf, size_t cap)
{
	struct spi_ctrl_rx c;

	if (buf == NULL || k_msgq_get(&ctrl_rx_q, &c, K_NO_WAIT) != 0) {
		return 0;
	}
	if (c.len > cap) {
		return -ENOMEM;
	}
	memcpy(buf, c.data, c.len);
	return c.len;
}

int remappr_radio_send_ctrl_reply(const uint8_t *frame, size_t len)
{
	uint8_t pl[1 + REMAPPR_RADIO_CTRL_MAX];
	int err;

	if (frame == NULL || len == 0U || len > REMAPPR_RADIO_CTRL_MAX) {
		return -EINVAL;
	}
	pl[0] = REMAPPR_RADIO_REPORT_CTRL;
	memcpy(&pl[1], frame, len);

	/* CTRL is never silently dropped (§14): without credit, wait for the
	 * coprocessor's next refill rather than aborting the reply FRAG chain. */
	int waited_us = 0;

	k_mutex_lock(&bus_lock, K_FOREVER);
	while (!remappr_spi_link_credits_take(&credits,
					      REMAPPR_SPI_LINK_CLASS_CTRL)) {
		k_mutex_unlock(&bus_lock);
		if (waited_us >= REMAPPR_RADIO_SPI_CTRL_CREDIT_WAIT_US) {
			return -EAGAIN; /* link stalled — let the host retry */
		}
		k_usleep(REMAPPR_RADIO_SPI_CTRL_CREDIT_POLL_US);
		waited_us += REMAPPR_RADIO_SPI_CTRL_CREDIT_POLL_US;
		k_mutex_lock(&bus_lock, K_FOREVER);
	}
	err = spi_send(REMAPPR_SPI_LINK_SEND_CTRL, 0, pl, 1 + len);
	k_mutex_unlock(&bus_lock);

	/* Pace consecutive CTRL frames. A §9.2 reply FRAG chain (e.g. GET_KEY_LAYOUT)
	 * is emitted as several back-to-back SEND_CTRL transactions, but the
	 * coprocessor's SPIS arms exactly one transceive per master transaction (the
	 * bring-up transport compromise, §16). With no gap the master can clock the
	 * next frame before the peripheral has re-armed, and that frame is lost — a
	 * truncated relayed reply. A short spacing lets the coprocessor re-arm between
	 * fragments; CTRL traffic is rare, so the added latency is invisible. */
	if (err == 0) {
		k_usleep(REMAPPR_RADIO_SPI_CTRL_PACING_US);
	}
	return err;
}

bool remappr_radio_ready(void)
{
	return atomic_get(&link_ready) != 0;
}

/* Issue a read-back verb and block until the rx thread delivers @p reply_type.
 * Caller holds readback_lock (serializes read-backs, so the readback_* slot is
 * read before another request can overwrite it). Returns 0 with the value cached
 * in the slot, or -ETIMEDOUT. Never call from the rx thread — it would deadlock
 * the reply it is waiting for. */
static int readback_wait(uint8_t verb, uint8_t reply_type)
{
	int err;

	k_sem_reset(&readback_done);
	atomic_set(&readback_want, reply_type);

	err = send_locked(verb, 0, NULL, 0);
	if (err == 0 && k_sem_take(&readback_done,
				   K_MSEC(REMAPPR_RADIO_SPI_READBACK_MS)) != 0) {
		err = -ETIMEDOUT;
	}
	atomic_set(&readback_want, 0);
	return err;
}

/* True once the handshake negotiated a peer that answers the read-back verbs.
 * negotiated_caps is published before link_negotiated in handle_frame, so an
 * observer seeing negotiated==1 also sees the matching caps. */
static bool readback_supported(void)
{
	return atomic_get(&link_negotiated) != 0 &&
	       (negotiated_caps & REMAPPR_SPI_LINK_CAP_READBACK) != 0U;
}

uint16_t remappr_radio_self_short_id(void)
{
	uint16_t id = 0U;

	/* Split tier (§14): the coprocessor owns the bond and link identity. A v3
	 * peer answers GET_SHORT_ID; a v2 peer (or no reply) leaves it unassigned,
	 * exactly as before the read-back verbs existed. */
	if (!readback_supported()) {
		return 0U;
	}
	k_mutex_lock(&readback_lock, K_FOREVER);
	if (readback_wait(REMAPPR_SPI_LINK_GET_SHORT_ID,
			  REMAPPR_SPI_LINK_SHORT_ID) == 0) {
		id = readback_short_id;
	}
	k_mutex_unlock(&readback_lock);
	return id;
}

int remappr_radio_error_counters(uint32_t *mic_fail, uint16_t *tx_chan_fail,
				 uint16_t *resync)
{
	int err;

	/* Split tier: the §20 counters live on the coprocessor. Fetch them over
	 * the v3 read-back verb; against a v2 peer keep the -ENOTSUP the caller
	 * (kb_control.c) already treats as "radio counters unavailable". */
	if (!readback_supported()) {
		return -ENOTSUP;
	}
	k_mutex_lock(&readback_lock, K_FOREVER);
	err = readback_wait(REMAPPR_SPI_LINK_GET_ERR_COUNTERS,
			    REMAPPR_SPI_LINK_ERR_COUNTERS);
	if (err == 0) {
		if (mic_fail != NULL) {
			*mic_fail = readback_errc.mic_fail;
		}
		if (tx_chan_fail != NULL) {
			*tx_chan_fail = readback_errc.tx_chan_fail;
		}
		if (resync != NULL) {
			*resync = readback_errc.link_resync;
		}
	}
	k_mutex_unlock(&readback_lock);
	return err;
}

/* ---- downlink dispatch (coprocessor -> main) --------------------------------- */

static void handle_frame(const struct remappr_spi_link_frame *f)
{
	if (!remappr_spi_link_is_r2m(f->type) &&
	    f->type != REMAPPR_SPI_LINK_VERSION) {
		LOG_WRN("Unexpected opcode 0x%02x from coprocessor", f->type);
		return;
	}

	switch (f->type) {
	case REMAPPR_SPI_LINK_VERSION: {
		struct remappr_spi_link_version local = {
			.min = REMAPPR_SPI_LINK_VERSION_MIN,
			.max = REMAPPR_SPI_LINK_VERSION_MAX,
			.caps = REMAPPR_SPI_LINK_CAP_READBACK,
		};
		struct remappr_spi_link_version remote;
		uint16_t caps = 0;
		int v;

		if (remappr_spi_link_parse_version(f, &remote) != REMAPPR_SPI_LINK_OK) {
			return;
		}
		v = remappr_spi_link_negotiate(&local, &remote, &caps);
		if (v < 0) {
			LOG_ERR("SPI link version mismatch (local %u-%u, radio %u-%u) — link held down",
				local.min, local.max, remote.min, remote.max);
			atomic_set(&link_negotiated, 0);
			return;
		}
		/* Publish caps before flagging negotiated so a getter observing
		 * link_negotiated==1 also sees the matching caps (§4.3 read-back). */
		negotiated_caps = caps;
		atomic_set(&link_negotiated, 1);
		LOG_INF("SPI link negotiated v%u%s", v,
			(caps & REMAPPR_SPI_LINK_CAP_READBACK) ? " +readback" : "");
		break;
	}
	case REMAPPR_SPI_LINK_CREDITS: {
		struct remappr_spi_link_credits adv;

		if (remappr_spi_link_parse_credits(f, &adv) != REMAPPR_SPI_LINK_OK) {
			return;
		}
		k_mutex_lock(&bus_lock, K_FOREVER);
		credits = adv;
		k_mutex_unlock(&bus_lock);
		break;
	}
	case REMAPPR_SPI_LINK_SHORT_ID:
		/* v3 reply to GET_SHORT_ID. Only signal the waiter that asked for it
		 * (readback_want), so an unsolicited frame can't wake a stale wait. */
		if (atomic_get(&readback_want) == REMAPPR_SPI_LINK_SHORT_ID &&
		    remappr_spi_link_parse_short_id(f, &readback_short_id) ==
			    REMAPPR_SPI_LINK_OK) {
			k_sem_give(&readback_done);
		}
		break;
	case REMAPPR_SPI_LINK_ERR_COUNTERS:
		if (atomic_get(&readback_want) == REMAPPR_SPI_LINK_ERR_COUNTERS &&
		    remappr_spi_link_parse_err_counters(f, &readback_errc) ==
			    REMAPPR_SPI_LINK_OK) {
			k_sem_give(&readback_done);
		}
		break;
	case REMAPPR_SPI_LINK_LINK_CONNECTED:
		atomic_set(&link_ready, 1);
		LOG_INF("Radio link connected");
		break;
	case REMAPPR_SPI_LINK_LINK_LOST:
		atomic_set(&link_ready, 0);
		LOG_INF("Radio link lost");
		break;
	case REMAPPR_SPI_LINK_PAIRING_DONE:
		LOG_INF("Pairing complete");
		break;
	case REMAPPR_SPI_LINK_RESET_NOTIFY:
		/* Coprocessor rebooted; it resumes its own session from the stored
		 * LTK (§14). Its link is fresh, so any prior version negotiation is
		 * stale — clear it and re-run the mode-select + version handshake
		 * (send_mode_version), which re-arms the read-back caps, then trigger
		 * the session resume. Without the re-negotiate a reboot reconnects
		 * (link_ready via a later LINK_CONNECTED) but leaves link_negotiated
		 * cleared, so the v3 read-back path stays dead until the next cold
		 * boot happens to catch the burst. */
		atomic_set(&link_ready, 0);
		atomic_set(&link_negotiated, 0);
		LOG_WRN("Coprocessor reset — re-establishing session");
		send_mode_version();
		(void)send_locked(REMAPPR_SPI_LINK_SESSION_RESUME, 0, NULL, 0);
		break;
	case REMAPPR_SPI_LINK_ERROR:
		LOG_ERR("Coprocessor error %u", f->len ? f->payload[0] : 0);
		break;
	case REMAPPR_SPI_LINK_RX_FRAME: {
		/* A §6 control request the coprocessor decrypted off the radio
		 * session and relayed up (payload[0] = REPORT_CTRL, payload[1..] =
		 * the plaintext 0xE2 frame). Stage it for control_poll() to dispatch;
		 * the sealed reply returns via remappr_radio_send_ctrl_reply(). */
		struct spi_ctrl_rx c;

		if (f->len < 2 || f->payload[0] != REMAPPR_RADIO_REPORT_CTRL) {
			LOG_DBG("RX_FRAME without a CTRL body (len %u)", f->len);
			break;
		}
		c.len = (uint8_t)(f->len - 1);
		if (c.len > sizeof(c.data)) {
			LOG_WRN("Relayed CTRL frame too large (%u B)", c.len);
			break;
		}
		memcpy(c.data, &f->payload[1], c.len);
		if (k_msgq_put(&ctrl_rx_q, &c, K_NO_WAIT) != 0) {
			LOG_WRN("Control RX queue full, relayed frame dropped");
		}
		break;
	}
	case REMAPPR_SPI_LINK_RSSI_UPDATE:
	case REMAPPR_SPI_LINK_CHANNEL_STATS:
	case REMAPPR_SPI_LINK_DONGLE_CONN:
	case REMAPPR_SPI_LINK_FW_STATUS:
		/* Telemetry / diagnostics — logged at the coprocessor; the main
		 * MCU has no action on these for keyboard output. */
		break;
	default:
		LOG_DBG("Unhandled opcode 0x%02x", f->type);
		break;
	}
}

static void data_ready_isr(const struct device *port, struct gpio_callback *cb,
			   uint32_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	k_sem_give(&data_ready_sem);
}

static void rx_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	uint32_t last_version_ms = 0; /* wall-clock of the last handshake retry */
	uint32_t last_status_ms = 0;  /* ... and of the last link-state re-query */

	while (true) {
		/* Wait for the edge ISR for low latency, but time out and re-poll
		 * the level so we still service the line if its rising edge was
		 * missed — e.g. the coprocessor already had DATA_READY asserted
		 * before we armed the interrupt (no reset sync), which otherwise
		 * wedges the whole reply path on an edge that never comes. */
		(void)k_sem_take(&data_ready_sem, K_MSEC(20));

		/* Drain every frame the coprocessor has staged while the line
		 * stays asserted. */
		while (gpio_pin_get_dt(&data_ready) == 1) {
			struct remappr_spi_link_frame f;
			int err;

			k_mutex_lock(&bus_lock, K_FOREVER);
			err = spi_recv(buf, &f);
			k_mutex_unlock(&bus_lock);

			if (err < 0) {
				if (err == REMAPPR_SPI_LINK_E_CRC) {
					LOG_WRN("RX CRC error");
				}
				break;
			}
			if (f.type == REMAPPR_SPI_LINK_NOP) {
				break; /* nothing staged after all */
			}
			handle_frame(&f);
		}

		/* Keep nudging the version handshake until the coprocessor answers.
		 * The init burst gives up after ~1 s, but the coprocessor can take
		 * several seconds to boot and cold-sync to the dongle after we pulse
		 * its reset; without this the link stayed down until the coprocessor
		 * happened to speak first (~48 s observed on the bench). Re-send on a
		 * wall-clock cadence while still unnegotiated — NOT gated on an idle
		 * timeout: once the coprocessor is up it streams CREDITS every ~100 ms,
		 * whose data-ready wakeups otherwise starved the old idle-poll counter
		 * and could leave a boot that missed the burst unnegotiated forever. */
		if (atomic_get(&link_negotiated)) {
			last_version_ms = 0;
			/* Negotiated but the link still reads down: ask for the
			 * CURRENT state on the same cadence. LINK_CONNECTED is only
			 * ever sent on the connect EDGE, so a main MCU that reboots
			 * (or is re-flashed) while the coprocessor stays up never
			 * hears one — link_ready sticks at 0, remappr_radio_ready()
			 * stays false, and the host-link arbiter can never pick the
			 * dongle. The 2.4 GHz leg is then silently dead until
			 * something happens to reset the coprocessor. GET_STATUS is
			 * already answered with LINK_CONNECTED/LINK_LOST
			 * (app/radio_coprocessor/src/spi_host.c); asking here rather
			 * than from the VERSION handler keeps the reply on the next
			 * drain instead of racing the transfer we are inside of.
			 * Self-limiting: it stops as soon as the state comes back
			 * connected, and a genuinely down link re-asks at the same
			 * slow cadence as the handshake retry. */
			if (!atomic_get(&link_ready)) {
				uint32_t now = k_uptime_get_32();

				if (last_status_ms == 0 ||
				    (uint32_t)(now - last_status_ms) >=
					    REMAPPR_RADIO_SPI_VERSION_RETRY_MS) {
					(void)send_locked(
						REMAPPR_SPI_LINK_GET_STATUS, 0,
						NULL, 0);
					last_status_ms = now;
				}
			} else {
				last_status_ms = 0;
			}
		} else {
			uint32_t now = k_uptime_get_32();

			if (last_version_ms == 0 ||
			    (uint32_t)(now - last_version_ms) >=
				    REMAPPR_RADIO_SPI_VERSION_RETRY_MS) {
				send_mode_version();
				last_version_ms = now;
			}
		}
	}
}

K_THREAD_STACK_DEFINE(rx_stack, 2048);
static struct k_thread rx_thread;

/* ---- bring-up ---------------------------------------------------------------- */

int remappr_radio_init(void)
{
	int err;

	k_mutex_init(&bus_lock);
	remappr_spi_link_credits_init(&credits);

	if (!spi_is_ready_dt(&spi_bus)) {
		LOG_ERR("SPI bus not ready");
		return -ENODEV;
	}
	if (!gpio_is_ready_dt(&data_ready)) {
		LOG_ERR("DATA_READY GPIO not ready");
		return -ENODEV;
	}

	/* Optional hardware reset pulse to start the coprocessor clean. */
	if (reset_line.port != NULL) {
		(void)gpio_pin_configure_dt(&reset_line, GPIO_OUTPUT_ACTIVE);
		k_msleep(5);
		(void)gpio_pin_set_dt(&reset_line, 0);
		k_msleep(20); /* let the coprocessor boot before we talk to it */
	}

	err = gpio_pin_configure_dt(&data_ready, GPIO_INPUT);
	if (err) {
		return err;
	}
	gpio_init_callback(&data_ready_cb, data_ready_isr, BIT(data_ready.pin));
	err = gpio_add_callback_dt(&data_ready, &data_ready_cb);
	if (err) {
		return err;
	}
	err = gpio_pin_interrupt_configure_dt(&data_ready, GPIO_INT_EDGE_TO_ACTIVE);
	if (err) {
		return err;
	}

	k_thread_create(&rx_thread, rx_stack, K_THREAD_STACK_SIZEOF(rx_stack),
			rx_thread_fn, NULL, NULL, NULL, K_PRIO_COOP(4), 0,
			K_NO_WAIT);
	k_thread_name_set(&rx_thread, "remappr_radio_spi");

	/* Select the 2.4 GHz personality + advertise our version. The coprocessor
	 * may still be booting when we first reach out, and its SPIS silently drops
	 * any frame it is not yet armed for, so re-send the mode select + version
	 * until it answers (its VERSION reply sets link_negotiated from the rx
	 * thread). This initial fast burst (~1 s at 25 ms) catches a ready
	 * coprocessor quickly; if it is still booting, the rx thread keeps retrying
	 * at ~240 ms (see rx_thread_fn), so a slow coprocessor still links up soon
	 * after it is ready instead of only when it happens to speak first. */
	for (int i = 0; i < 40 && !atomic_get(&link_negotiated); i++) {
		send_mode_version();
		k_msleep(25);
	}

	if (!atomic_get(&link_negotiated)) {
		LOG_WRN("Coprocessor not ready after the initial handshake burst; the "
			"rx thread will keep retrying (check SCK/MOSI/CS wiring or "
			"coprocessor power if the link never connects)");
		return 0;
	}

	(void)send_locked(REMAPPR_SPI_LINK_SESSION_RESUME, 0, NULL, 0);
	LOG_INF("Radio SPI link up (coprocessor split tier, v2 negotiated)");
	return 0;
}

/* ---- test seam --------------------------------------------------------------
 * Compiled ONLY for ztest builds (CONFIG_ZTEST), never shipping firmware: the
 * downlink dispatch and the link/version/credit state are file-static, so
 * tests/radio_link_spi reaches them through these thin accessors instead of
 * spinning up the rx thread + DATA_READY GPIO. handle_frame and the uplink API
 * (send_input/pair/...) still run verbatim — only the way the test injects a
 * coprocessor frame and reads back state is synthetic.
 */
#if defined(CONFIG_ZTEST)
/* Bring the bus mutex + credit window to a known empty state between cases
 * (init normally does this inside remappr_radio_init, which the test skips). */
void remappr_radio_spi_test_reset(void)
{
	k_mutex_init(&bus_lock);
	remappr_spi_link_credits_init(&credits);
	k_msgq_purge(&ctrl_rx_q);
	atomic_set(&link_ready, 0);
	atomic_set(&link_negotiated, 0);
	atomic_set(&readback_want, 0);
	negotiated_caps = 0;
	k_sem_reset(&readback_done);
	tx_seq = 0;
}

/* Inject one coprocessor->main frame through the real downlink dispatch. */
void remappr_radio_spi_test_dispatch(const struct remappr_spi_link_frame *f)
{
	handle_frame(f);
}

bool remappr_radio_spi_test_negotiated(void)
{
	return atomic_get(&link_negotiated) != 0;
}

uint16_t remappr_radio_spi_test_credit(uint8_t cls)
{
	return cls < REMAPPR_SPI_LINK_CLASS_COUNT ? credits.avail[cls] : 0U;
}
#endif /* CONFIG_ZTEST */
