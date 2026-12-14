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
 * Threading: the application threads call the output API. Input reports only
 * join a queue (in_pend) that a TX thread drains onto the SPI bus, so the
 * keyboard run loop never waits on the bus; control replies, pairing and
 * read-backs still go out on the caller's thread, under the bus mutex. A
 * dedicated RX thread blocks on the DATA_READY line (a GPIO IRQ gives a
 * semaphore), clocks each pending frame out of the coprocessor and dispatches
 * it. The coprocessor recovers its own session from
 * the stored LTK after any reset, so a RESET_NOTIFY here just re-issues
 * SET_MODE_2G4 + SESSION_RESUME and the link returns within a few ms (§14).
 *
 * SPI transfer sizing is a bring-up compromise (like phy_esb_dev's PRX/PTX
 * flip): every transfer is a fixed REMAPPR_SPI_LINK_FRAME_MAX block, NOP-padded.
 * It wastes bus bytes but needs no length pre-exchange; revisit at the bench.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/app_loop.h> /* wake the run loop for a control frame */
#include <remappr/radio.h>
#include <remappr/radio_proto.h>
#include <remappr/relay_timing.h> /* link speed plan S3 leg 3 */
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
 * the rest. The fix is coprocessor-side: a coprocessor built with its
 * always-armed SPIS backend advertises CAP_ARMED_RX, and the gap then shrinks to
 * CONFIG_REMAPPR_RADIO_SPI_ARMED_GAP_US (see send_gap_us). */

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
 * the send gap; this runs ONLY while unnegotiated, never on the steady-state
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

/* Minimum gap between the end of ANY transaction and the start of the next
 * WRITE, for the SPIS re-arm reason above. The case that made
 * it necessary is a write issued in reaction to a frame just read: the rx thread
 * reads CREDITS and, in the same breath, flushes held-back input — microseconds
 * after the coprocessor's transaction ended, so the frame met a deaf SPIS every
 * time. On HW that lost the final key release of a fast burst (latched while
 * the window was empty, flushed on the refill) in most runs. Reads need no
 * gate: one clocked into a deaf SPIS reads a NOP and the coprocessor keeps its
 * frame staged. Bus-mutex owned. */
static uint32_t last_xfer_cyc;
static bool any_xfer;

/* Credits the coprocessor advertises for our uplink classes (§14 flow control). */
static struct remappr_spi_link_credits credits;

static struct k_mutex bus_lock;   /* serializes SPI transfers + tx_seq + credits */
static K_SEM_DEFINE(data_ready_sem, 0, 1);
static struct gpio_callback data_ready_cb;

/* Our version advertisement — the single source for the VERSION frame we send
 * (send_mode_version) and the local range we negotiate against (handle_frame).
 * caps: CAP_READBACK and CAP_RADIO_CONFIG; a peer that lacks one never sets
 * it, so the AND drops it. */
static const struct remappr_spi_link_version local_version = {
	.min = REMAPPR_SPI_LINK_VERSION_MIN,
	.max = REMAPPR_SPI_LINK_VERSION_MAX,
	.caps = REMAPPR_SPI_LINK_CAP_READBACK | REMAPPR_SPI_LINK_CAP_RADIO_CONFIG |
		REMAPPR_SPI_LINK_CAP_KBD_EXT | REMAPPR_SPI_LINK_CAP_FW_VERSION |
		(IS_ENABLED(CONFIG_REMAPPR_RADIO_SPI_ARMED_GAP) ? REMAPPR_SPI_LINK_CAP_ARMED_RX
								: 0U),
};

/* The coprocessor's firmware version (FW_VERSION reply), for FW_GET_INFO:
 * major, minor, patch; coproc_ver_known 0 until a reply after a negotiation. */
static uint8_t coproc_ver[3];
static atomic_t coproc_ver_known;

bool remappr_radio_coproc_version(uint8_t out[3])
{
	if (atomic_get(&coproc_ver_known) == 0) {
		return false;
	}
	memcpy(out, coproc_ver, sizeof(coproc_ver));
	return true;
}

/* The radio settings of the active config (TBL_RADIO). The coprocessor has no
 * config store, so they live here and go out as SET_RADIO_CONFIG on every link
 * negotiation (a coprocessor reset forgets them) and on every change. The
 * mutex spans copy + send, so two senders cannot deliver an older copy last;
 * it is always taken before bus_lock. All-zero = build defaults. */
static K_MUTEX_DEFINE(radio_cfg_lock);
static struct remappr_radio_settings radio_cfg;

/* Full duplex: the coprocessor's SPIS presents whatever frame it has staged on
 * EVERY transaction, including the ones where we write a verb. Discarding MISO
 * on a write silently lost that frame for good (a relayed §6 request, a
 * read-back reply, LINK_CONNECTED, ...). spi_send() therefore clocks MISO into
 * xfer_rx (bus_lock owned) and parks any real frame here; the rx thread
 * dispatches it exactly like a frame it read itself. */
#define SIDE_RX_DEPTH 4
K_MSGQ_DEFINE(side_rx_q, REMAPPR_SPI_LINK_FRAME_MAX, SIDE_RX_DEPTH, 1);
static uint8_t xfer_rx[REMAPPR_SPI_LINK_FRAME_MAX];

/* Uplink input queue (in_lock owned). Input is full state, so the policy is
 * about which states to keep — never about losing the latest one:
 *
 *  - A producer (the host-link arbiter, on the keyboard run loop) only queues a
 *    report and wakes the tx thread, which owns the bus. It used to take
 *    bus_lock and send inline, so the run loop sat behind every relayed CTRL
 *    transfer, every rx read and the 3 ms send gate, and the engine's timers
 *    fired late under relay load.
 *  - Reports go out in the order they were produced, one SEND_INPUT each, while
 *    INPUT credit lasts, so a tap's or a macro's back-to-back states all reach
 *    the coprocessor, as they did when the producer sent inline.
 *  - With the credit window empty the queue collapses to the newest report of
 *    each type (mouse motion accumulates; buttons / wheel take the latest) and
 *    flushes as soon as credit returns — the next CREDITS refill or the next
 *    submit. Dropping the newest instead (the original behavior) lost key and
 *    media RELEASES and left them stuck on the host.
 *  - A full queue drops its oldest superseded report (one with a newer report
 *    of the same type behind it), so the latest state of every type survives.
 *
 * A sent frame can still be lost: SEND_INPUT is fire-and-forget, and the
 * coprocessor's SPIS is deaf for a moment between transactions (its arm thread
 * yields to the radio thread, so the gap widens under relay traffic). A frame
 * clocked into that gap vanishes with no error on either side, and nothing
 * re-sends it — a lost final release stays stuck on the host until the next
 * keypress. Input is full state, so the cure is to send it again: every change
 * owes INPUT_REFRESHES re-sends of the latest state of each type it touched,
 * one per CREDITS refill (~100 ms) that finds nothing else pending. The
 * coprocessor drops a re-send identical to what it already holds, so a frame
 * that did arrive costs no airtime. */
#define INPUT_REFRESHES 2U
#define IN_KBD      BIT(0)
#define IN_CONSUMER BIT(1)
#define IN_SYSTEM   BIT(2)
#define IN_MOUSE    BIT(3)

#define IN_Q_DEPTH CONFIG_REMAPPR_RADIO_SPI_INPUT_QUEUE
/* Four report types plus the one on the wire: a full queue then always holds a
 * superseded report to drop (pigeonhole), so a push never fails. */
BUILD_ASSERT(IN_Q_DEPTH >= 6, "the input queue needs room for every type + 2");

struct in_rep {
	uint8_t type; /* REMAPPR_RADIO_REPORT_* */
	union {
		uint8_t nkro[REMAPPR_KBD_NKRO_LEN]; /* usages 0..0xA7 */
		uint16_t consumer;
		uint8_t system;
		struct remappr_radio_mouse mouse;
	};
};

static struct k_spinlock in_lock;
static struct {
	struct in_rep q[IN_Q_DEPTH];
	uint8_t head;
	uint8_t count;
	bool sending; /* q[head] is on the wire: never merge into or drop it */
	/* Latest state produced per type, for the refresh re-sends. */
	uint8_t kbd_last[REMAPPR_KBD_NKRO_LEN];
	uint16_t consumer_last;
	uint8_t system_last;
	uint8_t mouse_buttons_sent; /* buttons of the last mouse frame sent */
	uint8_t refresh_owed;       /* re-sends still owed for the latest state */
	uint8_t touched;            /* IN_* types changed since the last refresh cycle */
} in_pend;

/* Wakes the tx thread (tx_thread_fn) to drain the input queue. */
static K_SEM_DEFINE(tx_sem, 0, 1);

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
/* Optional push forwarder (remappr_radio_set_ctrl_rx_cb); NULL = ctrl_rx_q. */
static atomic_ptr_t ctrl_rx_cb;
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
/* Arrival of the relayed request being served (0 = none), for leg DISPATCH:
 * the host keeps one relayed request in flight, so one stamp is enough; a
 * reply FRAG chain counts at its first fragment. */
static atomic_t dispatch_stamp;
#endif

/* ---- SPI transfer primitives ------------------------------------------------- */

/* The gap the coprocessor needs to re-arm its SPIS: short only once the link
 * negotiated CAP_ARMED_RX, so a coprocessor that rebooted into an older image
 * gets the long gap again until it has answered VERSION. */
static uint32_t send_gap_us(void)
{
#if defined(CONFIG_REMAPPR_RADIO_SPI_ARMED_GAP)
	if (atomic_get(&link_negotiated) != 0 &&
	    (negotiated_caps & REMAPPR_SPI_LINK_CAP_ARMED_RX) != 0U) {
		return CONFIG_REMAPPR_RADIO_SPI_ARMED_GAP_US;
	}
#endif
	return CONFIG_REMAPPR_RADIO_SPI_SEND_GAP_US;
}

/* Hold a write until the coprocessor has had the send gap since the last
 * transaction to re-arm its SPIS. Caller holds bus_lock. */
static void send_gap_wait(void)
{
	if (!any_xfer) {
		return;
	}

	uint32_t gap_us = send_gap_us();
	uint32_t since_us = k_cyc_to_us_floor32(k_cycle_get_32() - last_xfer_cyc);

	if (since_us < gap_us) {
		k_usleep((int32_t)(gap_us - since_us));
	}
}

/* Stamp the end of a transaction for send_gap_wait. Caller holds bus_lock. */
static void xfer_done(void)
{
	last_xfer_cyc = k_cycle_get_32();
	any_xfer = true;
}

/* Send one frame to the coprocessor, full duplex (see side_rx_q): a real frame
 * the coprocessor clocked back during this write is parked for the rx thread,
 * which dispatches it after we release the bus. Caller holds bus_lock. */
static int spi_send(uint8_t type, uint8_t flags, const uint8_t *payload, size_t len)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n;

	memset(buf, REMAPPR_SPI_LINK_NOP, sizeof(buf));
	n = remappr_spi_link_encode(buf, sizeof(buf), type, tx_seq++, flags,
				    payload, len);
	if (n < 0) {
		return -EINVAL;
	}

	const struct spi_buf tx = {.buf = buf, .len = sizeof(buf)};
	const struct spi_buf rx = {.buf = xfer_rx, .len = sizeof(xfer_rx)};
	const struct spi_buf_set tx_set = {.buffers = &tx, .count = 1};
	const struct spi_buf_set rx_set = {.buffers = &rx, .count = 1};

	send_gap_wait();

	int err = spi_transceive_dt(&spi_bus, &tx_set, &rx_set);

	xfer_done();
	if (err == 0 && remappr_spi_link_decode(xfer_rx, sizeof(xfer_rx), &f) > 0 &&
	    f.type != REMAPPR_SPI_LINK_NOP) {
		if (k_msgq_put(&side_rx_q, xfer_rx, K_NO_WAIT) == 0) {
			k_sem_give(&data_ready_sem); /* wake the rx thread to dispatch */
		} else {
			LOG_WRN("Side-RX queue full, frame 0x%02x dropped", f.type);
		}
	}
	return err;
}

/* Clock one frame out of the coprocessor into @p f (payload aliases @p buf). */
static int spi_recv(uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX],
		    struct remappr_spi_link_frame *f)
{
	const struct spi_buf rx = {.buf = buf, .len = REMAPPR_SPI_LINK_FRAME_MAX};
	const struct spi_buf_set rx_set = {.buffers = &rx, .count = 1};
	int err;

	err = spi_read_dt(&spi_bus, &rx_set);
	xfer_done();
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
	uint8_t vpl[REMAPPR_SPI_LINK_VERSION_PL_LEN];

	remappr_spi_link_put_version(vpl, &local_version);
	(void)send_locked(REMAPPR_SPI_LINK_SET_MODE, 0, &mode, 1);
	k_usleep(REMAPPR_RADIO_SPI_HANDSHAKE_PACING_US);
	(void)send_locked(REMAPPR_SPI_LINK_VERSION, 0, vpl, sizeof(vpl));
}

/* ---- uplink input path (remappr/radio.h) ------------------------------------- */

static int16_t sat_add16(int16_t a, int16_t b)
{
	int32_t s = (int32_t)a + b;

	return (int16_t)CLAMP(s, INT16_MIN, INT16_MAX);
}

static int8_t sat_add8(int8_t a, int8_t b)
{
	int32_t s = (int32_t)a + b;

	return (int8_t)CLAMP(s, INT8_MIN, INT8_MAX);
}

/* Fold @p src's relative motion into @p dst (buttons untouched). */
static void mouse_add_motion(struct remappr_radio_mouse *dst,
			     const struct remappr_radio_mouse *src)
{
	dst->dx = sat_add16(dst->dx, src->dx);
	dst->dy = sat_add16(dst->dy, src->dy);
	dst->wheel = sat_add8(dst->wheel, src->wheel);
	dst->hwheel = sat_add8(dst->hwheel, src->hwheel);
}

/* The queue helpers below all run under in_lock. */

static struct in_rep *in_q_at(uint8_t i)
{
	return &in_pend.q[(in_pend.head + i) % IN_Q_DEPTH];
}

/* Index of the next report after @p i with the same type, or count. */
static uint8_t in_q_next_same(uint8_t i)
{
	uint8_t type = in_q_at(i)->type;

	for (uint8_t j = i + 1U; j < in_pend.count; j++) {
		if (in_q_at(j)->type == type) {
			return j;
		}
	}
	return in_pend.count;
}

/* Drop report @p i, superseded by the same-type report at @p later. Mouse motion
 * is relative, so it carries into the later report instead of being lost. */
static void in_q_drop_superseded(uint8_t i, uint8_t later)
{
	if (in_q_at(i)->type == REMAPPR_RADIO_REPORT_MOUSE) {
		mouse_add_motion(&in_q_at(later)->mouse, &in_q_at(i)->mouse);
	}
	for (; i + 1U < in_pend.count; i++) {
		*in_q_at(i) = *in_q_at(i + 1U);
	}
	in_pend.count--;
}

/* First report that may be dropped or rewritten: not the one on the wire. */
static uint8_t in_q_first_mutable(void)
{
	return in_pend.sending ? 1U : 0U;
}

/* Keep only the newest report of each type (the credit window is empty). */
static void in_q_collapse(void)
{
	uint8_t i = in_q_first_mutable();

	while (i < in_pend.count) {
		uint8_t later = in_q_next_same(i);

		if (later < in_pend.count) {
			in_q_drop_superseded(i, later);
			continue;
		}
		i++;
	}
}

/* Full queue: drop the oldest superseded report (one always exists, see
 * IN_Q_DEPTH). */
static void in_q_make_room(void)
{
	for (uint8_t i = in_q_first_mutable(); i < in_pend.count; i++) {
		uint8_t later = in_q_next_same(i);

		if (later < in_pend.count) {
			in_q_drop_superseded(i, later);
			return;
		}
	}
}

/* Remember @p r as the latest state of its type (for the refresh re-sends). */
static void in_note_latest(const struct in_rep *r)
{
	switch (r->type) {
	case REMAPPR_RADIO_REPORT_KBD_STATE:
		memcpy(in_pend.kbd_last, r->nkro, sizeof(in_pend.kbd_last));
		break;
	case REMAPPR_RADIO_REPORT_CONSUMER:
		in_pend.consumer_last = r->consumer;
		break;
	case REMAPPR_RADIO_REPORT_SYSTEM:
		in_pend.system_last = r->system;
		break;
	default:
		break; /* mouse: only the buttons are re-sent, from what was sent */
	}
}

/* True when @p r adds nothing to the queue's tail: a motion-only mouse report
 * with the tail's buttons merges into it (motion accumulates, a click still
 * gets its own report), and a keyboard state equal to the tail is a no-op. The
 * report on the wire is never rewritten. */
static bool in_q_absorb(const struct in_rep *r)
{
	if (in_pend.count == 0U || (in_pend.sending && in_pend.count == 1U)) {
		return false;
	}

	struct in_rep *tail = in_q_at(in_pend.count - 1U);

	if (tail->type != r->type) {
		return false;
	}
	if (r->type == REMAPPR_RADIO_REPORT_MOUSE &&
	    tail->mouse.buttons == r->mouse.buttons) {
		mouse_add_motion(&tail->mouse, &r->mouse);
		return true;
	}
	return r->type == REMAPPR_RADIO_REPORT_KBD_STATE &&
	       memcmp(tail->nkro, r->nkro, sizeof(tail->nkro)) == 0;
}

static void in_q_push(const struct in_rep *r)
{
	in_note_latest(r);
	if (in_q_absorb(r)) {
		return;
	}
	if (in_pend.count == IN_Q_DEPTH) {
		in_q_make_room();
	}
	*in_q_at(in_pend.count) = *r;
	in_pend.count++;
}

/* The head report went out: retire it. */
static void in_q_sent_head(void)
{
	const struct in_rep *head = in_q_at(0);

	if (head->type == REMAPPR_RADIO_REPORT_MOUSE) {
		in_pend.mouse_buttons_sent = head->mouse.buttons;
	}
	in_pend.head = (uint8_t)((in_pend.head + 1U) % IN_Q_DEPTH);
	in_pend.count--;
}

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
static size_t in_rep_encode(const struct in_rep *r, uint8_t pl[1 + REMAPPR_KBD_NKRO_LEN])
{
	pl[0] = r->type;
	switch (r->type) {
	case REMAPPR_RADIO_REPORT_KBD_STATE: {
		/* The whole report only to a coprocessor that takes it; an older
		 * one requires exactly the 16-byte frame (usages 0..0x77). */
		const size_t n = ((negotiated_caps & REMAPPR_SPI_LINK_CAP_KBD_EXT) != 0U)
					 ? REMAPPR_KBD_NKRO_LEN
					 : REMAPPR_RADIO_KBD_PAYLOAD;

		memcpy(&pl[1], r->nkro, n);
		return 1U + n;
	}
	case REMAPPR_RADIO_REPORT_CONSUMER:
		pl[1] = (uint8_t)(r->consumer & 0xFFU);
		pl[2] = (uint8_t)(r->consumer >> 8);
		return 1U + REMAPPR_RADIO_CONSUMER_PAYLOAD;
	case REMAPPR_RADIO_REPORT_SYSTEM:
		pl[1] = r->system;
		return 1U + REMAPPR_RADIO_SYSTEM_PAYLOAD;
	default:
		(void)remappr_radio_mouse_encode(&r->mouse, &pl[1]);
		return 1U + REMAPPR_RADIO_MOUSE_PAYLOAD;
	}
}

/* Send queued input in order while INPUT credit lasts; with the window empty,
 * collapse what is left to the newest report of each type. Caller holds
 * bus_lock (credits + the wire); in_lock is dropped around each transfer so a
 * producer never waits for the bus. @return 0, or the SPI error of a failed send
 * (that report stays queued). */
static int flush_input_locked(void)
{
	uint8_t pl[1 + REMAPPR_KBD_NKRO_LEN];

	for (;;) {
		k_spinlock_key_t key = k_spin_lock(&in_lock);

		if (in_pend.count == 0U) {
			k_spin_unlock(&in_lock, key);
			return 0;
		}
		if (!remappr_spi_link_credits_take(&credits, REMAPPR_SPI_LINK_CLASS_INPUT)) {
			in_q_collapse(); /* flushed on the next CREDITS refill */
			k_spin_unlock(&in_lock, key);
			return 0;
		}
		size_t n = in_rep_encode(in_q_at(0), pl);

		in_pend.sending = true;
		k_spin_unlock(&in_lock, key);

		int err = spi_send(REMAPPR_SPI_LINK_SEND_INPUT, 0, pl, n);

		key = k_spin_lock(&in_lock);
		in_pend.sending = false;
		if (err == 0) {
			in_q_sent_head();
		}
		k_spin_unlock(&in_lock, key);
		if (err != 0) {
			/* Not delivered: it stays queued; return the credit. */
			remappr_spi_link_credits_add(&credits, REMAPPR_SPI_LINK_CLASS_INPUT, 1U);
			return err;
		}
	}
}

/* True while any input report is still queued. */
static bool input_held_back(void)
{
	k_spinlock_key_t key = k_spin_lock(&in_lock);
	bool held = in_pend.count != 0U;

	k_spin_unlock(&in_lock, key);
	return held;
}

/* Queue the latest state of every recently touched type again (one refresh).
 * Mouse motion was already delivered, so only the buttons go again. */
static void in_q_push_latest(uint8_t touched)
{
	struct in_rep r;

	if ((touched & IN_KBD) != 0U) {
		r = (struct in_rep){.type = REMAPPR_RADIO_REPORT_KBD_STATE};
		memcpy(r.nkro, in_pend.kbd_last, sizeof(r.nkro));
		in_q_push(&r);
	}
	if ((touched & IN_CONSUMER) != 0U) {
		r = (struct in_rep){.type = REMAPPR_RADIO_REPORT_CONSUMER,
				    .consumer = in_pend.consumer_last};
		in_q_push(&r);
	}
	if ((touched & IN_SYSTEM) != 0U) {
		r = (struct in_rep){.type = REMAPPR_RADIO_REPORT_SYSTEM,
				    .system = in_pend.system_last};
		in_q_push(&r);
	}
	if ((touched & IN_MOUSE) != 0U) {
		r = (struct in_rep){.type = REMAPPR_RADIO_REPORT_MOUSE,
				    .mouse = {.buttons = in_pend.mouse_buttons_sent}};
		in_q_push(&r);
	}
}

/* One refresh: re-queue the latest state of every recently touched type and
 * send it. Caller holds bus_lock. */
static void refresh_input_locked(void)
{
	k_spinlock_key_t key = k_spin_lock(&in_lock);

	if (in_pend.refresh_owed == 0U) {
		k_spin_unlock(&in_lock, key);
		return;
	}
	in_pend.refresh_owed--;
	in_q_push_latest(in_pend.touched);
	if (in_pend.refresh_owed == 0U) {
		in_pend.touched = 0U;
	}
	k_spin_unlock(&in_lock, key);
	(void)flush_input_locked();
}

/* Queue one input report and wake the tx thread. Never touches the bus, so the
 * caller (the keyboard run loop) is never held up by SPI traffic. A new state
 * owes fresh refresh re-sends of its type. */
static void submit_input(const struct in_rep *r, uint8_t in)
{
	k_spinlock_key_t key = k_spin_lock(&in_lock);

	in_q_push(r);
	in_pend.touched |= in;
	in_pend.refresh_owed = INPUT_REFRESHES;
	k_spin_unlock(&in_lock, key);
	k_sem_give(&tx_sem);
}

void remappr_radio_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd_state, usage, pressed);
}

void remappr_radio_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&kbd_state, modifiers);
}

static int submit_kbd_full(const uint8_t nkro[REMAPPR_KBD_NKRO_LEN])
{
	struct in_rep r = {.type = REMAPPR_RADIO_REPORT_KBD_STATE};

	memcpy(r.nkro, nkro, sizeof(r.nkro));
	submit_input(&r, IN_KBD);
	return remappr_radio_ready() ? 0 : -EAGAIN;
}

int remappr_radio_submit_nkro(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	uint8_t full[REMAPPR_KBD_NKRO_LEN] = {0};

	memcpy(full, nkro, REMAPPR_RADIO_KBD_PAYLOAD);
	return submit_kbd_full(full);
}

int remappr_radio_submit_kbd_ext(const uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD])
{
	ARG_UNUSED(ext);
	return -ENOTSUP; /* this tier sends the whole report: remappr_radio_submit() */
}

int remappr_radio_submit(void)
{
	uint8_t nkro[REMAPPR_KBD_NKRO_LEN];

	(void)remappr_kbd_build_nkro(&kbd_state, nkro);
	return submit_kbd_full(nkro);
}

int remappr_radio_input_mouse(const struct remappr_radio_mouse *m)
{
	if (m == NULL) {
		return -EINVAL;
	}

	struct in_rep r = {.type = REMAPPR_RADIO_REPORT_MOUSE, .mouse = *m};

	submit_input(&r, IN_MOUSE);
	return 0;
}

int remappr_radio_input_consumer(uint16_t usage)
{
	struct in_rep r = {.type = REMAPPR_RADIO_REPORT_CONSUMER, .consumer = usage};

	submit_input(&r, IN_CONSUMER);
	return 0;
}

/* The coprocessor's link core takes no gamepad over the SPI link yet: no
 * joystick image runs on the split tier (input-layout plan §7). */
int remappr_radio_input_gamepad(const uint8_t *report)
{
	ARG_UNUSED(report);
	return -ENOTSUP;
}

int remappr_radio_input_system(uint8_t usage)
{
	struct in_rep r = {.type = REMAPPR_RADIO_REPORT_SYSTEM, .system = usage};

	submit_input(&r, IN_SYSTEM);
	return 0;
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

/* The §5 role this node last reported (0 = none yet). The coprocessor keeps it
 * only in RAM, so like the radio settings it goes out again on every link
 * negotiation: a coprocessor reboot left the dongle's roster at the paired
 * default (STANDALONE_MAIN) for a cluster main. */
static atomic_t link_role;

static int role_send(void)
{
	uint8_t role = (uint8_t)atomic_get(&link_role);

	if (role == 0U || atomic_get(&link_negotiated) == 0) {
		return 0; /* nothing to say yet, or sent on the next negotiation */
	}
	return send_locked(REMAPPR_SPI_LINK_SET_ROLE, 0, &role, 1);
}

int remappr_radio_set_role(uint8_t role)
{
	/* The link session lives on the coprocessor (§14); relay the §5 role
	 * byte over SPI link v2 and it queues the REPORT_ROLE uplink there. */
	atomic_set(&link_role, role);
	return role_send();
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

void remappr_radio_set_ctrl_rx_cb(remappr_radio_ctrl_rx_cb cb)
{
	atomic_ptr_set(&ctrl_rx_cb, (void *)cb);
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
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	remappr_relay_timing_end(REMAPPR_RELAY_LEG_DISPATCH,
				 (uint32_t)atomic_set(&dispatch_stamp, 0));
#endif

	/* A §9.2 reply FRAG chain (e.g. GET_KEY_LAYOUT) is several back-to-back
	 * SEND_CTRL transactions, and the coprocessor's SPIS arms exactly one
	 * transceive per master transaction (the bring-up transport compromise,
	 * §16): with no gap the next fragment meets a deaf peripheral and the reply
	 * is truncated. spi_send's send gate already holds every write until
	 * the send gap after the previous transaction, so there is nothing left to
	 * wait for here. (A sleep here used to cost the caller — the keyboard run
	 * loop, servicing a relayed request — another 3 ms on every reply.) */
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

int remappr_radio_relay_stats(uint16_t out[REMAPPR_RELAY_STAT_COUNT])
{
	/* Split tier: the radio link, and so the relay leg, runs on the
	 * coprocessor, and no SPI verb carries these counters yet. */
	ARG_UNUSED(out);
	return -ENOTSUP;
}

/* ---- radio settings (device-config plan, step 2) ------------------------------ */

/* Send the current radio settings when the negotiated peer takes them. */
static int radio_cfg_send(void)
{
	uint8_t pl[REMAPPR_RADIO_SETTINGS_LEN];
	int err = 0;

	if (atomic_get(&link_negotiated) == 0 ||
	    (negotiated_caps & REMAPPR_SPI_LINK_CAP_RADIO_CONFIG) == 0U) {
		return 0; /* sent on the next negotiation, or never to an old peer */
	}
	k_mutex_lock(&radio_cfg_lock, K_FOREVER);
	remappr_radio_settings_put(pl, &radio_cfg);
	err = send_locked(REMAPPR_SPI_LINK_SET_RADIO_CONFIG, 0, pl, sizeof(pl));
	k_mutex_unlock(&radio_cfg_lock);
	if (err) {
		LOG_WRN("SET_RADIO_CONFIG send failed (%d)", err);
	}
	return err;
}

int remappr_radio_apply_settings(const struct remappr_radio_settings *s)
{
	struct remappr_radio_settings n;

	if (!remappr_radio_settings_normalize(s, &n)) {
		return -EINVAL;
	}
	k_mutex_lock(&radio_cfg_lock, K_FOREVER);
	radio_cfg = n;
	k_mutex_unlock(&radio_cfg_lock);
	return radio_cfg_send();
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
		struct remappr_spi_link_version remote;
		uint16_t caps = 0;
		int v;

		if (remappr_spi_link_parse_version(f, &remote) != REMAPPR_SPI_LINK_OK) {
			return;
		}
		v = remappr_spi_link_negotiate(&local_version, &remote, &caps);
		if (v < 0) {
			LOG_ERR("SPI link version mismatch (local %u-%u, radio %u-%u) — link held down",
				local_version.min, local_version.max, remote.min, remote.max);
			atomic_set(&link_negotiated, 0);
			return;
		}
		/* Publish caps before flagging negotiated so a getter observing
		 * link_negotiated==1 also sees the matching caps (§4.3 read-back). */
		negotiated_caps = caps;
		bool was_negotiated = atomic_set(&link_negotiated, 1) != 0;

		LOG_INF("SPI link negotiated v%u%s%s%s", v,
			(caps & REMAPPR_SPI_LINK_CAP_READBACK) ? " +readback" : "",
			(caps & REMAPPR_SPI_LINK_CAP_RADIO_CONFIG) ? " +radio-config" : "",
			(caps & REMAPPR_SPI_LINK_CAP_ARMED_RX) ? " +armed-rx" : "");
		/* The handshake is re-sent until answered, so several VERSION
		 * replies can arrive; push the settings once per negotiation. */
		if (!was_negotiated) {
			(void)radio_cfg_send();
			(void)role_send();
			/* The peer may be a different image now: forget its version
			 * and ask again (an older peer lacks the cap: none). */
			atomic_set(&coproc_ver_known, 0);
			if ((caps & REMAPPR_SPI_LINK_CAP_FW_VERSION) != 0U) {
				(void)send_locked(REMAPPR_SPI_LINK_GET_FW_VERSION, 0, NULL, 0);
			}
		}
		break;
	}
	case REMAPPR_SPI_LINK_CREDITS: {
		struct remappr_spi_link_credits adv;

		if (remappr_spi_link_parse_credits(f, &adv) != REMAPPR_SPI_LINK_OK) {
			return;
		}
		k_mutex_lock(&bus_lock, K_FOREVER);
		credits = adv;
		/* Refill: send whatever input state the empty window held back;
		 * on a refill with nothing held back, re-send the latest state in
		 * case its frame was lost on the wire (see in_pend). */
		bool held_back = input_held_back();

		(void)flush_input_locked();
		if (!held_back) {
			refresh_input_locked();
		}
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
	case REMAPPR_SPI_LINK_FW_VERSION:
		if (f->len >= sizeof(coproc_ver) && f->payload != NULL) {
			memcpy(coproc_ver, f->payload, sizeof(coproc_ver));
			atomic_set(&coproc_ver_known, 1);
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

		remappr_radio_ctrl_rx_cb cb =
			(remappr_radio_ctrl_rx_cb)atomic_ptr_get(&ctrl_rx_cb);

		if (cb != NULL) {
			cb(&f->payload[1], c.len);
			break;
		}
		memcpy(c.data, &f->payload[1], c.len);
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
		atomic_set(&dispatch_stamp, (atomic_val_t)remappr_relay_timing_stamp());
#endif
		if (k_msgq_put(&ctrl_rx_q, &c, K_NO_WAIT) != 0) {
			LOG_WRN("Control RX queue full, relayed frame dropped");
		}
		remappr_app_loop_wake(); /* served by the run loop */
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

/* Dispatch the frames spi_send() caught on MISO during our own writes. Runs on
 * the rx thread only, so handle_frame stays single-threaded and never runs
 * under bus_lock (it takes the lock itself). */
static void drain_side_rx(void)
{
	uint8_t raw[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;

	while (k_msgq_get(&side_rx_q, raw, K_NO_WAIT) == 0) {
		if (remappr_spi_link_decode(raw, sizeof(raw), &f) > 0) {
			handle_frame(&f);
		}
	}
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
		drain_side_rx();

		/* Drain every frame the coprocessor has staged while the line
		 * stays asserted. */
		int nop_retries = 0;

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
				/* DATA_READY is up but the transaction clocked a NOP:
				 * the coprocessor armed this transfer BEFORE queueing
				 * the frame it announced and re-stages only between
				 * transactions. Re-read after a short gap instead of
				 * falling back to the 20 ms poll (no new edge comes). */
				if (nop_retries++ < CONFIG_REMAPPR_RADIO_SPI_NOP_RETRIES) {
					k_usleep(CONFIG_REMAPPR_RADIO_SPI_NOP_RETRY_US);
					continue;
				}
				break;
			}
			nop_retries = 0;
			handle_frame(&f);
			drain_side_rx();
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
			 * (app/remappr/src/coproc/spi_host.c); asking here rather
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

K_THREAD_STACK_DEFINE(rx_stack, CONFIG_REMAPPR_RADIO_SPI_RX_STACK_SIZE);
static struct k_thread rx_thread;

/* Drains the input queue onto the bus (see in_pend). Cooperative and one step
 * below the rx thread: a submit wakes it at once, so input still leaves without
 * delay when the bus is free, but its waits for bus_lock and the send gate are
 * its own, not the producer's. */
static void tx_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		(void)k_sem_take(&tx_sem, K_FOREVER);
		k_mutex_lock(&bus_lock, K_FOREVER);
		(void)flush_input_locked();
		k_mutex_unlock(&bus_lock);
	}
}

K_THREAD_STACK_DEFINE(tx_stack, CONFIG_REMAPPR_RADIO_SPI_TX_STACK_SIZE);
static struct k_thread tx_thread;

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
	k_thread_create(&tx_thread, tx_stack, K_THREAD_STACK_SIZEOF(tx_stack),
			tx_thread_fn, NULL, NULL, NULL, K_PRIO_COOP(5), 0,
			K_NO_WAIT);
	k_thread_name_set(&tx_thread, "remappr_radio_tx");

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
	LOG_INF("Radio SPI link up (coprocessor split tier)");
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
	memset(&in_pend, 0, sizeof(in_pend));
	k_sem_reset(&tx_sem);
	atomic_ptr_clear(&ctrl_rx_cb);
	k_msgq_purge(&ctrl_rx_q);
	k_msgq_purge(&side_rx_q);
	atomic_set(&link_ready, 0);
	atomic_set(&link_negotiated, 0);
	atomic_set(&readback_want, 0);
	negotiated_caps = 0;
	k_sem_reset(&readback_done);
	tx_seq = 0;
	any_xfer = false;
	memset(&radio_cfg, 0, sizeof(radio_cfg));
	atomic_set(&link_role, 0);
}

/* Drain the input queue the way the tx thread does (no tx thread here: the test
 * never runs remappr_radio_init). */
void remappr_radio_spi_test_flush(void)
{
	k_mutex_lock(&bus_lock, K_FOREVER);
	(void)flush_input_locked();
	k_mutex_unlock(&bus_lock);
}

/* Inject one coprocessor->main frame through the real downlink dispatch. */
void remappr_radio_spi_test_dispatch(const struct remappr_spi_link_frame *f)
{
	handle_frame(f);
}

/* Run the rx thread's side-RX drain: dispatch frames the coprocessor clocked
 * back on MISO during the main's own writes. */
void remappr_radio_spi_test_drain_side(void)
{
	drain_side_rx();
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
