/*
 * Radio coprocessor host link — SPI link v2 peripheral side (plan §14, M7.5c).
 *
 * The split-tier coprocessor is the SPI peripheral; the main MCU clocks the
 * bus. This bridge sits between the framed SPI link (M7.5a codec) and the local
 * 2.4 GHz link stack (the LOCAL radio_link service via remappr/radio.h — the
 * coprocessor runs the device-side core, §17 crypto and bonds itself, §13/§14):
 *
 *   main -> coprocessor    decode frame -> remappr_radio_* call
 *     SET_MODE_2G4           (already the active personality; logged)
 *     VERSION                reply with our supported range
 *     SEND_INPUT             inject report into the local link core
 *     PAIR_START / _STOP     remappr_radio_pair()
 *     SESSION_RESUME         no-op (the local stack resumes from its stored
 *                            bond at init; logged)
 *
 *   coprocessor -> main    status the main MCU acts on
 *     RESET_NOTIFY           once at boot — tells the main to SESSION_RESUME
 *     LINK_CONNECTED/_LOST   tracks remappr_radio_ready() transitions
 *     CREDITS                periodic full-window advertisement (§14 flow ctrl)
 *
 * Transport model (BRING-UP COMPROMISE — bench TODO): fixed
 * REMAPPR_SPI_LINK_FRAME_MAX transfers, NOP-padded, no length pre-exchange; the
 * peripheral arms one blocking spi_transceive per master transaction. The exact
 * full-duplex framing contract with the main side (separate write/read there)
 * must be unified and validated on real hardware (§16).
 *
 * Re-arm discipline (§16 reliability fix): the SPIS is deaf between a completed
 * transceive and the next arm, so the arm thread does the bare minimum inline
 * (drain the tx queue, transceive, copy the raw RX bytes out) and hands each
 * real frame to a separate dispatch thread. Dispatching inline would keep the
 * peripheral unarmed across a radio-core call — long enough for the master to
 * clock a frame into a deaf SPIS and lose it (relayed-read frag-drop). The arm
 * thread stays BELOW the radio thread so it never preempts the real-time ESB
 * TDMA; decoupling dispatch is what keeps its re-arm loop tight.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "spi_host.h"

#include <remappr/radio.h>
#include <remappr/radio_proto.h>
#include <remappr/spi_link.h>

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_coproc_spi, LOG_LEVEL_INF);

#define SPIS_NODE     DT_NODELABEL(coproc_spis)
#define COPROC_NODE   DT_NODELABEL(remappr_coproc)

static const struct device *const spis = DEVICE_DT_GET(SPIS_NODE);
static const struct gpio_dt_spec data_ready =
	GPIO_DT_SPEC_GET(COPROC_NODE, data_ready_gpios);

static const struct spi_config spis_cfg = {
	.frequency = 0, /* ignored for a peripheral — the master drives the clock */
	.operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_OP_MODE_SLAVE,
};

/* Periodic credit window advertised to the main MCU. Input is superseded by
 * newer state, so a small window is fine; control is rare and never dropped. */
#define CREDIT_INPUT_WINDOW CONFIG_REMAPPR_COPROC_CREDIT_INPUT_WINDOW
#define CREDIT_CTRL_WINDOW  CONFIG_REMAPPR_COPROC_CREDIT_CTRL_WINDOW
#define CREDIT_PERIOD_MS    CONFIG_REMAPPR_COPROC_CREDIT_PERIOD_MS

/* ---- outbound frame queue (coprocessor -> main) -------------------------------- */

struct out_frame {
	uint8_t type;
	uint8_t flags;
	uint8_t len;
	/* Sized for a relayed §6 control frame (RX_FRAME = REPORT_CTRL byte + up to
	 * REMAPPR_RADIO_CTRL_MAX of 0xE2 frame); the status frames (credits, link
	 * state, version, error) all fit comfortably below this. */
	uint8_t pl[1 + REMAPPR_RADIO_CTRL_MAX];
};

K_MSGQ_DEFINE(out_q, sizeof(struct out_frame), 8, 4);

static uint8_t tx_seq; /* radio->main sequence (slave-thread owned) */

static void enqueue(uint8_t type, uint8_t flags, const uint8_t *pl, uint8_t len)
{
	struct out_frame f = {.type = type, .flags = flags, .len = len};

	if (len > sizeof(f.pl)) {
		return;
	}
	if (len != 0) {
		memcpy(f.pl, pl, len);
	}
	if (k_msgq_put(&out_q, &f, K_NO_WAIT) != 0) {
		LOG_WRN("Outbound queue full, status frame dropped");
		return;
	}
	(void)gpio_pin_set_dt(&data_ready, 1); /* announce a pending frame */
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

/* SPI frames received from the main MCU — a liveness tally surfaced on a
 * diagnostic LED so the bench can see the SPI link actually exchanging. */
static volatile uint32_t rx_from_main;

uint32_t remappr_coproc_spi_host_rx_count(void)
{
	return rx_from_main;
}

static void handle_rx(const struct remappr_spi_link_frame *f)
{
	rx_from_main++;
	if (!remappr_spi_link_is_m2r(f->type) &&
	    f->type != REMAPPR_SPI_LINK_VERSION) {
		LOG_WRN("Unexpected opcode 0x%02x from main", f->type);
		return;
	}

	switch (f->type) {
	case REMAPPR_SPI_LINK_VERSION: {
		uint8_t vpl[4] = {REMAPPR_SPI_LINK_VERSION_MIN,
				  REMAPPR_SPI_LINK_VERSION_MAX, 0, 0};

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
	case REMAPPR_SPI_LINK_SESSION_RESUME:
		/* The local stack already resumed from its stored bond at init. */
		LOG_INF("SESSION_RESUME (local stack resumes from bond)");
		break;
	case REMAPPR_SPI_LINK_GET_STATUS:
		enqueue(remappr_radio_ready() ? REMAPPR_SPI_LINK_LINK_CONNECTED
					      : REMAPPR_SPI_LINK_LINK_LOST,
			0, NULL, 0);
		break;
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

/* ---- SPI peripheral loop ------------------------------------------------------- */

/* Raw inbound frame handed from the arm thread to the dispatch thread. A full
 * copy of the transceive RX buffer: the decoded frame view's payload aliases
 * this buffer, so the dispatch thread must own it — the arm thread overwrites
 * its own rx_buf on the very next transaction. */
struct rx_raw {
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
};

K_MSGQ_DEFINE(rx_raw_q, sizeof(struct rx_raw), 8, 4);

/* Arm thread: keep the SPIS armed as tightly as possible. Everything here is
 * bounded and non-blocking apart from the transceive itself, so the deaf window
 * between transactions stays in the microseconds. Frame dispatch (which reaches
 * into the radio core and can block/yield) is deferred to rx_proc_thread_fn. */
static void spis_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	uint8_t rx_buf[REMAPPR_SPI_LINK_FRAME_MAX];
	uint8_t tx_buf[REMAPPR_SPI_LINK_FRAME_MAX];

	while (true) {
		struct out_frame f;
		bool have_tx = (k_msgq_get(&out_q, &f, K_NO_WAIT) == 0);

		memset(tx_buf, REMAPPR_SPI_LINK_NOP, sizeof(tx_buf));
		if (have_tx) {
			(void)remappr_spi_link_encode(tx_buf, sizeof(tx_buf),
						      f.type, tx_seq++, f.flags,
						      f.pl, f.len);
			(void)gpio_pin_set_dt(&data_ready, 1);
		}

		const struct spi_buf tx = {.buf = tx_buf, .len = sizeof(tx_buf)};
		const struct spi_buf rx = {.buf = rx_buf, .len = sizeof(rx_buf)};
		const struct spi_buf_set tx_set = {.buffers = &tx, .count = 1};
		const struct spi_buf_set rx_set = {.buffers = &rx, .count = 1};

		/* Blocks until the main MCU clocks a transaction. */
		int ret = spi_transceive(spis, &spis_cfg, &tx_set, &rx_set);

		/* Lower DATA_READY once the queue is drained. */
		if (k_msgq_num_used_get(&out_q) == 0) {
			(void)gpio_pin_set_dt(&data_ready, 0);
		}

		if (ret < 0) {
			LOG_WRN("SPIS transceive failed (%d)", ret);
			continue;
		}

		/* Peek only to filter NOP/garbage so the dispatch queue stays
		 * clean; hand the raw bytes off and re-arm immediately. */
		struct remappr_spi_link_frame in;

		if (remappr_spi_link_decode(rx_buf, sizeof(rx_buf), &in) > 0 &&
		    in.type != REMAPPR_SPI_LINK_NOP) {
			struct rx_raw r;

			memcpy(r.buf, rx_buf, sizeof(r.buf));
			if (k_msgq_put(&rx_raw_q, &r, K_NO_WAIT) != 0) {
				LOG_WRN("RX dispatch queue full, frame dropped");
			}
		}
	}
}

K_THREAD_STACK_DEFINE(spis_stack, 1024);
static struct k_thread spis_thread;

/* Dispatch thread: re-decode from our own copy (payload then aliases r.buf) and
 * run the frame handler, which may block/yield in the radio core. Kept off the
 * arm thread so that work never widens the SPIS deaf window. */
static void rx_proc_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	struct rx_raw r;
	struct remappr_spi_link_frame in;

	while (true) {
		(void)k_msgq_get(&rx_raw_q, &r, K_FOREVER);

		if (remappr_spi_link_decode(r.buf, sizeof(r.buf), &in) > 0 &&
		    in.type != REMAPPR_SPI_LINK_NOP) {
			handle_rx(&in);
		}
	}
}

K_THREAD_STACK_DEFINE(rx_proc_stack, CONFIG_REMAPPR_COPROC_SPIS_STACK_SIZE);
static struct k_thread rx_proc_thread;

/* ---- status loop (link state + periodic credits) ------------------------------- */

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
			last_ready = ready;
		}

		/* Refill the main MCU's send window (it overwrites its mirror). */
		struct remappr_spi_link_credits c;
		uint8_t cpl[4];

		remappr_spi_link_credits_init(&c);
		remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_INPUT,
					     CREDIT_INPUT_WINDOW);
		remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_CTRL,
					     CREDIT_CTRL_WINDOW);
		cpl[0] = (uint8_t)c.avail[REMAPPR_SPI_LINK_CLASS_INPUT];
		cpl[1] = (uint8_t)(c.avail[REMAPPR_SPI_LINK_CLASS_INPUT] >> 8);
		cpl[2] = (uint8_t)c.avail[REMAPPR_SPI_LINK_CLASS_CTRL];
		cpl[3] = (uint8_t)(c.avail[REMAPPR_SPI_LINK_CLASS_CTRL] >> 8);
		enqueue(REMAPPR_SPI_LINK_CREDITS, 0, cpl, sizeof(cpl));

		k_msleep(CREDIT_PERIOD_MS);
	}
}

K_THREAD_STACK_DEFINE(status_stack, 1536);
static struct k_thread status_thread;

/* ---- inbound control relay (radio -> main, RUCP §6 split tier) ------------------
 * The local link core decrypts app->node CTRL frames off the radio session and
 * stages them in its ctrl_rx_q; the coprocessor runs no control dispatcher, so
 * we poll that queue and forward each frame up as RX_FRAME (payload[0] =
 * REPORT_CTRL, payload[1..] = the plaintext 0xE2 frame). The main MCU dispatches
 * it and returns the sealed reply as SEND_CTRL, which handle_rx feeds back into
 * remappr_radio_send_ctrl_reply() to TX to the dongle. Poll (no notify hook on
 * the queue); control frames are rare, so a few ms of latency is invisible next
 * to the RF round-trip.
 */
static void ctrl_forward_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	uint8_t frame[REMAPPR_RADIO_CTRL_MAX];
	uint8_t pl[1 + REMAPPR_RADIO_CTRL_MAX];

	while (true) {
		int n = remappr_radio_poll_ctrl(frame, sizeof(frame));

		if (n <= 0) {
			k_msleep(CONFIG_REMAPPR_COPROC_CTRL_POLL_MS);
			continue;
		}
		pl[0] = REMAPPR_RADIO_REPORT_CTRL;
		memcpy(&pl[1], frame, n);
		enqueue(REMAPPR_SPI_LINK_RX_FRAME, 0, pl, (uint8_t)(1 + n));
	}
}

K_THREAD_STACK_DEFINE(ctrl_fwd_stack, 1536);
static struct k_thread ctrl_fwd_thread;

/* ---- bring-up ------------------------------------------------------------------ */

int remappr_coproc_spi_host_init(void)
{
	int err;

	if (!device_is_ready(spis)) {
		LOG_ERR("SPIS device not ready");
		return -ENODEV;
	}
	if (!gpio_is_ready_dt(&data_ready)) {
		LOG_ERR("DATA_READY GPIO not ready");
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&data_ready, GPIO_OUTPUT_INACTIVE);
	if (err) {
		return err;
	}

	/* The arm thread sits BELOW the radio link thread (COOP 4): raising it above
	 * the radio to tighten SPIS re-arm was tried on HW and did not reduce dropped
	 * SEND_CTRL fragments while it did perturb the radio (an added whole-request
	 * miss), so the radio keeps priority. The deaf window is instead narrowed by
	 * moving frame dispatch off this thread (rx_proc_thread): the arm loop's only
	 * non-blocking work is decode + copy + queue. A residual re-arm gap remains
	 * (one transceive per master transaction, §16) — the true fix is an
	 * always-armed / double-buffered SPIS, a separate driver-level change. */
	k_thread_create(&spis_thread, spis_stack,
			K_THREAD_STACK_SIZEOF(spis_stack), spis_thread_fn,
			NULL, NULL, NULL, K_PRIO_COOP(5), 0, K_NO_WAIT);
	k_thread_name_set(&spis_thread, "coproc_spis");

	/* Dispatch runs below the radio thread (preemptible), so frame handling
	 * yields to airtime and never holds up the arm thread's re-arm. */
	k_thread_create(&rx_proc_thread, rx_proc_stack,
			K_THREAD_STACK_SIZEOF(rx_proc_stack), rx_proc_thread_fn,
			NULL, NULL, NULL, K_PRIO_PREEMPT(6), 0, K_NO_WAIT);
	k_thread_name_set(&rx_proc_thread, "coproc_rx_proc");

	k_thread_create(&status_thread, status_stack,
			K_THREAD_STACK_SIZEOF(status_stack), status_thread_fn,
			NULL, NULL, NULL, K_PRIO_PREEMPT(7), 0, K_NO_WAIT);
	k_thread_name_set(&status_thread, "coproc_status");

	k_thread_create(&ctrl_fwd_thread, ctrl_fwd_stack,
			K_THREAD_STACK_SIZEOF(ctrl_fwd_stack),
			ctrl_forward_thread_fn, NULL, NULL, NULL,
			K_PRIO_PREEMPT(7), 0, K_NO_WAIT);
	k_thread_name_set(&ctrl_fwd_thread, "coproc_ctrl_fwd");

	LOG_INF("SPI host link up (2.4G personality)");
	return 0;
}
