/*
 * Split-tier radio backend glue (subsys/remappr/radio_link/radio_link_spi.c):
 * the downlink dispatch (handle_frame) and the uplink credit/flow path. The SPI
 * link v2 *codec* is proven in tests/spi_link and the radio core in
 * tests/radio_phy; this suite covers only the shim between them — version
 * negotiation, credit accounting, link-state transitions, the reset-recovery
 * re-issue, and the SEND_INPUT / SEND_CTRL framing convention.
 *
 * Mechanism: a spi-emul bus (app.overlay) carries the remappr,spi-link node, so
 * the file's DT specs resolve and every uplink spi_write_dt lands in a capture
 * callback. Coprocessor->main frames are injected straight into handle_frame
 * through a CONFIG_ZTEST test seam, so no rx thread / DATA_READY GPIO is needed.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>
#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/spi_emul.h>

#include <remappr/radio.h>
#include <remappr/radio_proto.h>
#include <remappr/spi_link.h>

/* Test seam exported by radio_link_spi.c under CONFIG_ZTEST. */
void remappr_radio_spi_test_reset(void);
void remappr_radio_spi_test_dispatch(const struct remappr_spi_link_frame *f);
void remappr_radio_spi_test_drain_side(void);
bool remappr_radio_spi_test_negotiated(void);
uint16_t remappr_radio_spi_test_credit(uint8_t cls);
void remappr_radio_spi_test_flush(void);

/* ---- coproc simulator (v3 read-back responder) ---------------------------
 * The read-back getters (remappr_radio_self_short_id / _error_counters) issue a
 * verb and BLOCK on a reply the rx thread normally delivers. There is no rx
 * thread here, so a small simulator thread plays the coprocessor: the capture
 * emulator wakes it when the main sends GET_SHORT_ID / GET_ERR_COUNTERS, and it
 * injects the matching reply through the real downlink dispatch — so the
 * getter's send->block->reply round-trip completes on native_sim. Per-verb
 * replies mirror the coprocessor's handle_rx (app/remappr/src/coproc/spi_host.c).
 * The values it reports are test-set (sim_short_id / sim_errc). */
static K_SEM_DEFINE(sim_req_sem, 0, 1);
static uint8_t sim_req_type; /* last read-back opcode the main sent */
static uint16_t sim_short_id;
static struct remappr_spi_link_err_counters sim_errc;

/* Called from the emulator's tx path (main's context): if @p frame is a
 * read-back request, stash the opcode and wake the responder. */
static void sim_note_tx(const uint8_t *frame, size_t len)
{
	struct remappr_spi_link_frame f;

	if (remappr_spi_link_decode(frame, len, &f) <= 0) {
		return;
	}
	if (f.type == REMAPPR_SPI_LINK_GET_SHORT_ID ||
	    f.type == REMAPPR_SPI_LINK_GET_ERR_COUNTERS) {
		sim_req_type = f.type;
		k_sem_give(&sim_req_sem);
	}
}

static void sim_dispatch_reply(uint8_t reply_type, const uint8_t *pl, size_t len)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n = remappr_spi_link_encode(buf, sizeof(buf), reply_type, 0, 0, pl, len);

	if (n > 0 && remappr_spi_link_decode(buf, n, &f) == n) {
		remappr_radio_spi_test_dispatch(&f);
	}
}

static void sim_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		k_sem_take(&sim_req_sem, K_FOREVER);

		if (sim_req_type == REMAPPR_SPI_LINK_GET_SHORT_ID) {
			uint8_t pl[2] = {(uint8_t)(sim_short_id & 0xFFU),
					 (uint8_t)(sim_short_id >> 8)};

			sim_dispatch_reply(REMAPPR_SPI_LINK_SHORT_ID, pl, sizeof(pl));
		} else if (sim_req_type == REMAPPR_SPI_LINK_GET_ERR_COUNTERS) {
			uint8_t pl[8] = {
				(uint8_t)(sim_errc.mic_fail & 0xFFU),
				(uint8_t)((sim_errc.mic_fail >> 8) & 0xFFU),
				(uint8_t)((sim_errc.mic_fail >> 16) & 0xFFU),
				(uint8_t)((sim_errc.mic_fail >> 24) & 0xFFU),
				(uint8_t)(sim_errc.tx_chan_fail & 0xFFU),
				(uint8_t)(sim_errc.tx_chan_fail >> 8),
				(uint8_t)(sim_errc.link_resync & 0xFFU),
				(uint8_t)(sim_errc.link_resync >> 8),
			};

			sim_dispatch_reply(REMAPPR_SPI_LINK_ERR_COUNTERS, pl,
					   sizeof(pl));
		}
	}
}

K_THREAD_STACK_DEFINE(sim_stack, 2048);
static struct k_thread sim_thread;

/* ---- uplink capture (the coprocessor side of the bus) -------------------- */

#define CAP_MAX 24
static uint8_t cap_buf[CAP_MAX][REMAPPR_SPI_LINK_FRAME_MAX];
static size_t cap_n;

/* One-shot frame the simulated coprocessor has staged on MISO: it is clocked
 * back during the main's NEXT transaction, whatever that transaction is (the
 * SPIS is full duplex — exactly the case a write must not discard). */
static uint8_t miso_frame[REMAPPR_SPI_LINK_FRAME_MAX];
static size_t miso_len;

static int radio_emul_io(const struct emul *target, const struct spi_config *config,
			 const struct spi_buf_set *tx, const struct spi_buf_set *rx)
{
	ARG_UNUSED(target);
	ARG_UNUSED(config);

	if (tx != NULL && tx->count >= 1 && tx->buffers[0].buf != NULL && cap_n < CAP_MAX) {
		size_t len = MIN(tx->buffers[0].len, sizeof(cap_buf[0]));

		memcpy(cap_buf[cap_n++], tx->buffers[0].buf, len);
		/* Let the coproc simulator answer a read-back request the main sent. */
		sim_note_tx(cap_buf[cap_n - 1], len);
	}
	/* MISO: NOP-padded, carrying the staged frame (if any) once. */
	if (rx != NULL && rx->count >= 1 && rx->buffers[0].buf != NULL) {
		memset(rx->buffers[0].buf, REMAPPR_SPI_LINK_NOP, rx->buffers[0].len);
		if (miso_len != 0U && miso_len <= rx->buffers[0].len) {
			memcpy(rx->buffers[0].buf, miso_frame, miso_len);
			miso_len = 0U;
		}
	}
	return 0;
}

static const struct spi_emul_api radio_emul_api = {
	.io = radio_emul_io,
};

/* The spi-emul controller calls DEVICE_DT_GET on every okay child, so the
 * driverless remappr,spi-link node needs a device to exist. A no-op stub is
 * enough: emul_init_for_bus just warns "no emulator" and skips it at boot, and
 * the suite registers the real capture emulator by hand (spi_emul_register). */
static int radio_coproc_stub_init(const struct device *dev)
{
	ARG_UNUSED(dev);
	return 0;
}
DEVICE_DT_DEFINE(DT_NODELABEL(radio_coproc), radio_coproc_stub_init, NULL, NULL, NULL,
		 POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEVICE, NULL);

static struct emul emul_target;  /* spi_emul_register only reads ->dev->name */
static struct spi_emul cap_emul;

/* ---- frame injection / capture helpers ----------------------------------- */

static void dispatch(uint8_t type, const uint8_t *pl, size_t len)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n = remappr_spi_link_encode(buf, sizeof(buf), type, 0, 0, pl, len);

	zassert_true(n > 0, "encode of 0x%02x failed (%d)", type, n);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n, "decode failed");
	remappr_radio_spi_test_dispatch(&f);
}

static void dispatch_version(uint8_t min, uint8_t max)
{
	struct remappr_spi_link_version v = {.min = min, .max = max, .caps = 0};
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n = remappr_spi_link_encode_version(buf, sizeof(buf), 0, &v);

	zassert_true(n > 0);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	remappr_radio_spi_test_dispatch(&f);
}

static void dispatch_credits(uint16_t input, uint16_t ctrl)
{
	struct remappr_spi_link_credits c;
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n;

	remappr_spi_link_credits_init(&c);
	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_INPUT, input);
	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_CTRL, ctrl);
	n = remappr_spi_link_encode_credits(buf, sizeof(buf), 0, &c);
	zassert_true(n > 0);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	remappr_radio_spi_test_dispatch(&f);
}

static void cap_get(size_t i, struct remappr_spi_link_frame *f)
{
	zassert_true(i < cap_n, "no captured frame %zu (have %zu)", i, cap_n);
	zassert_true(remappr_spi_link_decode(cap_buf[i], sizeof(cap_buf[i]), f) > 0,
		     "captured frame %zu did not decode", i);
}

/* A submit only queues the report; the tx thread drains the queue right after
 * (it is woken by the submit and outranks the caller). These do both, so a case
 * sees what the coprocessor receives in production. */
static void submit_kbd(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	(void)remappr_radio_submit_nkro(nkro);
	remappr_radio_spi_test_flush();
}

static void submit_consumer(uint16_t usage)
{
	zassert_ok(remappr_radio_input_consumer(usage));
	remappr_radio_spi_test_flush();
}

static void submit_mouse(const struct remappr_radio_mouse *m)
{
	zassert_ok(remappr_radio_input_mouse(m));
	remappr_radio_spi_test_flush();
}

/* Assert captured frame @p i is a KBD_STATE whose NKRO byte 2 is @p b2. */
static void expect_kbd(size_t i, uint8_t b2)
{
	struct remappr_spi_link_frame f;

	cap_get(i, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SEND_INPUT, "frame %zu type", i);
	zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_KBD_STATE, "frame %zu kind", i);
	zassert_equal(f.payload[1 + 2], b2, "frame %zu: nkro[2] 0x%02x != 0x%02x", i,
		      f.payload[1 + 2], b2);
}

static void expect_consumer(size_t i, uint16_t usage)
{
	struct remappr_spi_link_frame f;

	cap_get(i, &f);
	zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_CONSUMER, "frame %zu kind", i);
	zassert_equal(f.payload[1] | (f.payload[2] << 8), usage, "frame %zu usage", i);
}

/* ---- suite --------------------------------------------------------------- */

static void *suite_setup(void)
{
	const struct device *bus = DEVICE_DT_GET(DT_NODELABEL(test_spi));

	zassert_true(device_is_ready(bus), "spi-emul bus not ready");

	emul_target.dev = bus;
	cap_emul.target = &emul_target;
	cap_emul.api = &radio_emul_api;
	cap_emul.chipsel = 0; /* radio_coproc reg = <0> */
	zassert_ok(spi_emul_register(bus, &cap_emul), "spi_emul_register failed");

	/* Start the coproc simulator so read-back round-trips can complete. */
	k_thread_create(&sim_thread, sim_stack, K_THREAD_STACK_SIZEOF(sim_stack),
			sim_thread_fn, NULL, NULL, NULL, K_PRIO_COOP(5), 0,
			K_NO_WAIT);
	k_thread_name_set(&sim_thread, "sim_coproc");
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	remappr_radio_spi_test_reset();
	cap_n = 0;
	miso_len = 0U;
	sim_short_id = 0;
	memset(&sim_errc, 0, sizeof(sim_errc));
	k_sem_reset(&sim_req_sem);
}

ZTEST_SUITE(radio_link_spi_glue, NULL, suite_setup, before, NULL, NULL);

/* ---- downlink dispatch: version handshake -------------------------------- */

ZTEST(radio_link_spi_glue, test_version_match_negotiates)
{
	zassert_false(remappr_radio_spi_test_negotiated());
	dispatch_version(REMAPPR_SPI_LINK_VERSION_MIN, REMAPPR_SPI_LINK_VERSION_MAX);
	zassert_true(remappr_radio_spi_test_negotiated(),
		     "overlapping version range should negotiate");
}

ZTEST(radio_link_spi_glue, test_version_mismatch_holds_link_down)
{
	/* Negotiate, then prove a disjoint range clears it (link held down, §36). */
	dispatch_version(REMAPPR_SPI_LINK_VERSION_MIN, REMAPPR_SPI_LINK_VERSION_MAX);
	zassert_true(remappr_radio_spi_test_negotiated());

	dispatch_version(REMAPPR_SPI_LINK_VERSION_MAX + 5, REMAPPR_SPI_LINK_VERSION_MAX + 9);
	zassert_false(remappr_radio_spi_test_negotiated(),
		      "disjoint version must hold the link down");
}

/* ---- downlink dispatch: credit accounting -------------------------------- */

ZTEST(radio_link_spi_glue, test_advertised_credits_are_stored)
{
	dispatch_credits(3, 5);
	zassert_equal(remappr_radio_spi_test_credit(REMAPPR_SPI_LINK_CLASS_INPUT), 3);
	zassert_equal(remappr_radio_spi_test_credit(REMAPPR_SPI_LINK_CLASS_CTRL), 5);
}

/* ---- downlink dispatch: link state --------------------------------------- */

ZTEST(radio_link_spi_glue, test_link_connected_lost_toggle_ready)
{
	zassert_false(remappr_radio_ready());
	dispatch(REMAPPR_SPI_LINK_LINK_CONNECTED, NULL, 0);
	zassert_true(remappr_radio_ready(), "LINK_CONNECTED should set ready");
	dispatch(REMAPPR_SPI_LINK_LINK_LOST, NULL, 0);
	zassert_false(remappr_radio_ready(), "LINK_LOST should clear ready");
}

ZTEST(radio_link_spi_glue, test_reset_notify_reestablishes_session)
{
	struct remappr_spi_link_frame f;

	/* Negotiate first: a coprocessor reboot must invalidate that prior
	 * negotiation, since the fresh coprocessor has not re-answered VERSION. */
	dispatch_version(REMAPPR_SPI_LINK_VERSION_MIN, REMAPPR_SPI_LINK_VERSION_MAX);
	zassert_true(remappr_radio_spi_test_negotiated());
	dispatch(REMAPPR_SPI_LINK_LINK_CONNECTED, NULL, 0);
	zassert_true(remappr_radio_ready());
	cap_n = 0; /* only look at what RESET_NOTIFY itself emits */

	dispatch(REMAPPR_SPI_LINK_RESET_NOTIFY, NULL, 0);

	zassert_false(remappr_radio_ready(), "reset must drop the link");
	zassert_false(remappr_radio_spi_test_negotiated(),
		      "reset must clear the stale negotiation until the coprocessor "
		      "re-answers VERSION");
	zassert_equal(cap_n, 3,
		      "reset should re-issue SET_MODE + VERSION + SESSION_RESUME");

	cap_get(0, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SET_MODE);
	zassert_equal(f.len, 1);
	zassert_equal(f.payload[0], REMAPPR_SPI_LINK_MODE_2G4);

	cap_get(1, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_VERSION,
		      "reset must re-run the version handshake so the read-back "
		      "caps re-arm");

	cap_get(2, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SESSION_RESUME);
}

/* ---- downlink dispatch: guards / no-ops ---------------------------------- */

ZTEST(radio_link_spi_glue, test_dispatch_ignores_main_to_radio_opcode)
{
	/* SEND_INPUT is a main->radio verb; the downlink guard must drop it
	 * without touching link state or generating any uplink. */
	dispatch(REMAPPR_SPI_LINK_SEND_INPUT, NULL, 0);
	zassert_false(remappr_radio_spi_test_negotiated());
	zassert_false(remappr_radio_ready());
	zassert_equal(cap_n, 0);
}

ZTEST(radio_link_spi_glue, test_telemetry_frames_are_noops)
{
	dispatch(REMAPPR_SPI_LINK_PAIRING_DONE, NULL, 0);
	dispatch(REMAPPR_SPI_LINK_RX_FRAME, NULL, 0);
	dispatch(REMAPPR_SPI_LINK_RSSI_UPDATE, NULL, 0);
	zassert_false(remappr_radio_ready());
	zassert_equal(cap_n, 0, "telemetry must not generate uplink");
}

/* ---- uplink: input flow control + framing -------------------------------- */

ZTEST(radio_link_spi_glue, test_submit_without_credit_drops)
{
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	submit_kbd(nkro);
	zassert_equal(cap_n, 0, "input with no credit drops-oldest, never sends");
	zassert_equal(remappr_radio_spi_test_credit(REMAPPR_SPI_LINK_CLASS_INPUT), 0);
}

ZTEST(radio_link_spi_glue, test_submit_with_credit_frames_send_input)
{
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];
	struct remappr_spi_link_frame f;

	for (size_t i = 0; i < sizeof(nkro); i++) {
		nkro[i] = (uint8_t)(0xA0 + i);
	}
	dispatch_credits(2, 0);

	submit_kbd(nkro);

	zassert_equal(cap_n, 1, "one SEND_INPUT expected");
	cap_get(0, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SEND_INPUT);
	zassert_equal(f.len, 1U + REMAPPR_RADIO_KBD_PAYLOAD);
	zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_KBD_STATE,
		      "payload[0] must carry the report type");
	zassert_mem_equal(&f.payload[1], nkro, sizeof(nkro), "nkro body mismatch");
	zassert_equal(remappr_radio_spi_test_credit(REMAPPR_SPI_LINK_CLASS_INPUT), 1,
		      "exactly one input credit should be spent");
}

/* Drop-OLDEST: with the window empty, input is latched (latest state wins per
 * type) and flushed on the next CREDITS refill — the final key RELEASE must
 * reach the coprocessor, never be the frame that gets dropped. */
ZTEST(radio_link_spi_glue, test_input_without_credit_flushes_latest_on_refill)
{
	uint8_t press[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0, 0x10};
	uint8_t release[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	struct remappr_spi_link_frame f;

	submit_kbd(press);
	submit_kbd(release);
	submit_consumer(0x00E9);
	submit_consumer(0); /* media release */
	zassert_equal(cap_n, 0, "nothing may be sent without credit");

	dispatch_credits(4, 0);

	zassert_equal(cap_n, 2, "one latest frame per pending type");
	cap_get(0, &f);
	zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_KBD_STATE);
	zassert_mem_equal(&f.payload[1], release, sizeof(release),
			  "the latest (released) state must be what is sent");
	cap_get(1, &f);
	zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_CONSUMER);
	zassert_equal(f.payload[1] | (f.payload[2] << 8), 0, "consumer release");
	zassert_equal(remappr_radio_spi_test_credit(REMAPPR_SPI_LINK_CLASS_INPUT), 2);
}

/* Mouse motion is relative: deltas accumulate while the window is empty, the
 * buttons take the latest value. */
ZTEST(radio_link_spi_glue, test_mouse_accumulates_without_credit)
{
	struct remappr_radio_mouse a = {.buttons = 1, .dx = 5, .dy = -3, .wheel = 1};
	struct remappr_radio_mouse b = {.buttons = 0, .dx = 7, .dy = -4, .wheel = 2};
	struct remappr_radio_mouse got;
	struct remappr_spi_link_frame f;

	submit_mouse(&a);
	submit_mouse(&b);
	zassert_equal(cap_n, 0);

	dispatch_credits(1, 0);
	zassert_equal(cap_n, 1);
	cap_get(0, &f);
	zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_MOUSE);
	zassert_equal(remappr_radio_mouse_decode(&f.payload[1], &got), REMAPPR_RP_OK);
	zassert_equal(got.dx, 12);
	zassert_equal(got.dy, -7);
	zassert_equal(got.wheel, 3);
	zassert_equal(got.buttons, 0, "buttons are state: latest wins");
}

/* A SEND_INPUT frame can vanish into a deaf SPIS with no error on either side.
 * The latest state therefore goes again on the next two quiet refills, so a lost
 * final key RELEASE heals instead of sticking until the next keypress — and the
 * re-sends stop, so an idle link carries no input traffic. */
ZTEST(radio_link_spi_glue, test_refill_resends_latest_state_then_stops)
{
	uint8_t press[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0x80};
	uint8_t release[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	struct remappr_spi_link_frame f;

	dispatch_credits(8, 0);
	submit_kbd(press);
	submit_kbd(release); /* say this one is lost */
	submit_consumer(0);
	zassert_equal(cap_n, 3);

	for (int refill = 0; refill < 2; refill++) {
		cap_n = 0;
		dispatch_credits(8, 0);
		zassert_equal(cap_n, 2, "refill %d: one re-send per touched type", refill);
		cap_get(0, &f);
		zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_KBD_STATE);
		zassert_mem_equal(&f.payload[1], release, sizeof(release),
				  "the re-send must be the latest (released) state");
		cap_get(1, &f);
		zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_CONSUMER);
	}

	cap_n = 0;
	dispatch_credits(8, 0);
	zassert_equal(cap_n, 0, "re-sends must stop once owed ones are spent");
}

/* A refill that flushes held-back input is that state's own delivery, not a
 * re-send; mouse re-sends carry the buttons only (motion already went). */
ZTEST(radio_link_spi_glue, test_refresh_skips_flush_refill_and_resends_buttons_only)
{
	struct remappr_radio_mouse m = {.buttons = 1, .dx = 9, .dy = 2, .wheel = 1};
	struct remappr_radio_mouse got;
	struct remappr_spi_link_frame f;

	submit_mouse(&m); /* no credit: held back */
	dispatch_credits(8, 0);
	zassert_equal(cap_n, 1, "the flush refill sends the held state only");

	cap_n = 0;
	dispatch_credits(8, 0);
	zassert_equal(cap_n, 1);
	cap_get(0, &f);
	zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_MOUSE);
	zassert_equal(remappr_radio_mouse_decode(&f.payload[1], &got), REMAPPR_RP_OK);
	zassert_equal(got.buttons, 1, "held button state is re-sent");
	zassert_equal(got.dx, 0, "motion is never re-sent");
	zassert_equal(got.dy, 0);
	zassert_equal(got.wheel, 0);
}

/* A submit never touches the bus: the caller (the keyboard run loop) must not
 * wait behind relayed CTRL traffic or the send gate. The tx thread sends. */
ZTEST(radio_link_spi_glue, test_submit_only_queues)
{
	uint8_t press[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0, 0x10};

	dispatch_credits(4, 0);
	(void)remappr_radio_submit_nkro(press);
	zassert_ok(remappr_radio_input_consumer(0x00E9));
	zassert_equal(cap_n, 0, "a submit must not send inline");

	remappr_radio_spi_test_flush();
	zassert_equal(cap_n, 2);
	expect_kbd(0, 0x10);
	expect_consumer(1, 0x00E9);
}

/* With credit, every queued state goes out, in production order — a tap or a
 * macro emitted in one engine pump keeps each of its states, and a media key
 * produced before a keyboard state is sent first. */
ZTEST(radio_link_spi_glue, test_queued_states_all_sent_in_order)
{
	uint8_t k1[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0, 0x01};
	uint8_t up[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	uint8_t k2[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0, 0x02};

	dispatch_credits(8, 0);
	zassert_ok(remappr_radio_input_consumer(0x00B5));
	(void)remappr_radio_submit_nkro(k1);
	(void)remappr_radio_submit_nkro(up);
	(void)remappr_radio_submit_nkro(k2);
	(void)remappr_radio_submit_nkro(up);
	remappr_radio_spi_test_flush();

	zassert_equal(cap_n, 5, "every state must be sent");
	expect_consumer(0, 0x00B5);
	expect_kbd(1, 0x01);
	expect_kbd(2, 0x00);
	expect_kbd(3, 0x02);
	expect_kbd(4, 0x00);
}

/* Credit runs out mid-queue: what is sent went out in order, and the rest
 * collapses to the newest report of each type for the next refill. */
ZTEST(radio_link_spi_glue, test_credit_runs_out_mid_queue)
{
	uint8_t k1[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0, 0x01};
	uint8_t up[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	uint8_t k2[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0, 0x02};

	dispatch_credits(2, 0);
	(void)remappr_radio_submit_nkro(k1);
	(void)remappr_radio_submit_nkro(up);
	(void)remappr_radio_submit_nkro(k2);
	zassert_ok(remappr_radio_input_consumer(0x00E9));
	(void)remappr_radio_submit_nkro(up);
	zassert_ok(remappr_radio_input_consumer(0));
	remappr_radio_spi_test_flush();
	zassert_equal(cap_n, 2);
	expect_kbd(0, 0x01);
	expect_kbd(1, 0x00);

	cap_n = 0;
	dispatch_credits(8, 0);
	zassert_equal(cap_n, 2, "one newest report per type after the refill");
	expect_kbd(0, 0x00);
	expect_consumer(1, 0);
}

/* A full queue drops its oldest superseded report: the latest state of every
 * type survives, and the order of what is kept is unchanged. */
ZTEST(radio_link_spi_glue, test_full_queue_keeps_latest_of_each_type)
{
	const int extra = 5;

	zassert_ok(remappr_radio_input_consumer(0x00E9)); /* oldest, never superseded */
	for (int i = 1; i <= CONFIG_REMAPPR_RADIO_SPI_INPUT_QUEUE + extra; i++) {
		uint8_t k[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0, (uint8_t)i};

		(void)remappr_radio_submit_nkro(k);
	}
	dispatch_credits(32, 0);

	zassert_equal(cap_n, CONFIG_REMAPPR_RADIO_SPI_INPUT_QUEUE, "the queue was full");
	expect_consumer(0, 0x00E9);
	for (size_t i = 1; i < cap_n; i++) {
		expect_kbd(i, (uint8_t)(i + extra + 1));
	}
}

/* Motion-only mouse reports merge into a queued one with the same buttons; a
 * button change gets its own report, so a quick click is never merged away. */
ZTEST(radio_link_spi_glue, test_mouse_merges_motion_keeps_clicks)
{
	struct remappr_radio_mouse mv1 = {.dx = 3};
	struct remappr_radio_mouse mv2 = {.dx = 4, .dy = 1};
	struct remappr_radio_mouse down = {.buttons = 1};
	struct remappr_radio_mouse up = {.buttons = 0};
	struct remappr_radio_mouse got;
	struct remappr_spi_link_frame f;

	dispatch_credits(8, 0);
	zassert_ok(remappr_radio_input_mouse(&mv1));
	zassert_ok(remappr_radio_input_mouse(&mv2));
	zassert_ok(remappr_radio_input_mouse(&down));
	zassert_ok(remappr_radio_input_mouse(&up));
	remappr_radio_spi_test_flush();

	zassert_equal(cap_n, 3, "motion merged; press and release kept apart");
	cap_get(0, &f);
	zassert_equal(remappr_radio_mouse_decode(&f.payload[1], &got), REMAPPR_RP_OK);
	zassert_equal(got.dx, 7);
	zassert_equal(got.dy, 1);
	cap_get(1, &f);
	zassert_equal(remappr_radio_mouse_decode(&f.payload[1], &got), REMAPPR_RP_OK);
	zassert_equal(got.buttons, 1);
	cap_get(2, &f);
	zassert_equal(remappr_radio_mouse_decode(&f.payload[1], &got), REMAPPR_RP_OK);
	zassert_equal(got.buttons, 0);
}

/* Full duplex: a frame the coprocessor had staged when the main WROTE a verb
 * rides back on MISO and must be dispatched, not discarded. */
ZTEST(radio_link_spi_glue, test_frame_clocked_during_write_is_dispatched)
{
	int n = remappr_spi_link_encode(miso_frame, sizeof(miso_frame),
					REMAPPR_SPI_LINK_LINK_CONNECTED, 0, 0, NULL, 0);

	zassert_true(n > 0);
	miso_len = (size_t)n;

	zassert_ok(remappr_radio_pair(true)); /* a plain main->coproc write */
	zassert_equal(cap_n, 1);
	zassert_false(remappr_radio_ready(), "dispatch happens on the rx side");

	remappr_radio_spi_test_drain_side();
	zassert_true(remappr_radio_ready(),
		     "LINK_CONNECTED clocked during a write must not be lost");
}

/* ---- uplink: control-reply relay (RUCP §6) ------------------------------- */

ZTEST(radio_link_spi_glue, test_ctrl_reply_rejects_bad_len)
{
	uint8_t frame[REMAPPR_RADIO_CTRL_MAX + 1] = {0};

	zassert_equal(remappr_radio_send_ctrl_reply(NULL, 4), -EINVAL);
	zassert_equal(remappr_radio_send_ctrl_reply(frame, 0), -EINVAL);
	zassert_equal(remappr_radio_send_ctrl_reply(frame, sizeof(frame)), -EINVAL);
	zassert_equal(cap_n, 0);
}

ZTEST(radio_link_spi_glue, test_ctrl_reply_without_credit_backpressures)
{
	uint8_t frame[8] = {1, 2, 3, 4, 5, 6, 7, 8};

	/* CTRL is never silently dropped: no credit -> -EAGAIN so the caller
	 * retries, unlike the input class which drops-oldest. */
	zassert_equal(remappr_radio_send_ctrl_reply(frame, sizeof(frame)), -EAGAIN);
	zassert_equal(cap_n, 0);
}

ZTEST(radio_link_spi_glue, test_ctrl_reply_frames_send_ctrl)
{
	uint8_t frame[8] = {0xE2, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
	struct remappr_spi_link_frame f;

	dispatch_credits(0, 1);
	zassert_ok(remappr_radio_send_ctrl_reply(frame, sizeof(frame)));

	zassert_equal(cap_n, 1);
	cap_get(0, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SEND_CTRL);
	zassert_equal(f.len, 1U + sizeof(frame));
	zassert_equal(f.payload[0], REMAPPR_RADIO_REPORT_CTRL);
	zassert_mem_equal(&f.payload[1], frame, sizeof(frame), NULL);
	zassert_equal(remappr_radio_spi_test_credit(REMAPPR_SPI_LINK_CLASS_CTRL), 0);
}

/* ---- uplink: link-control verbs ------------------------------------------ */

ZTEST(radio_link_spi_glue, test_pair_unpair_emit_link_verbs)
{
	struct remappr_spi_link_frame f;

	zassert_ok(remappr_radio_pair(true));
	cap_get(0, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_PAIR_START);

	cap_n = 0;
	zassert_ok(remappr_radio_pair(false));
	cap_get(0, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_PAIR_STOP);

	cap_n = 0;
	zassert_ok(remappr_radio_unpair());
	cap_get(0, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_UNPAIR);
}

/* ---- split-tier identity / inbound-ctrl stubs ---------------------------- */

ZTEST(radio_link_spi_glue, test_self_short_id_unassigned)
{
	/* Not negotiated (no v3 peer): the read-back is gated off, so the getter
	 * reports 0 without touching the wire — the pre-v3 behavior. */
	zassert_equal(remappr_radio_self_short_id(), 0);
	zassert_equal(cap_n, 0, "an ungated read-back must not hit the wire");
}

/* Negotiate a v3 peer advertising CAP_READBACK, so the read-back getters are
 * live and the coproc simulator answers them. */
static void negotiate_v3_readback(void)
{
	struct remappr_spi_link_version v = {
		.min = 2, .max = 3, .caps = REMAPPR_SPI_LINK_CAP_READBACK,
	};
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n = remappr_spi_link_encode_version(buf, sizeof(buf), 0, &v);

	zassert_true(n > 0);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	remappr_radio_spi_test_dispatch(&f);
	zassert_true(remappr_radio_spi_test_negotiated());
}

ZTEST(radio_link_spi_glue, test_readback_short_id_roundtrip)
{
	negotiate_v3_readback();
	sim_short_id = 0x0042;

	/* The getter issues GET_SHORT_ID; the simulator replies SHORT_ID; the value
	 * flows back through the real downlink dispatch. */
	zassert_equal(remappr_radio_self_short_id(), 0x0042);
}

ZTEST(radio_link_spi_glue, test_readback_err_counters_roundtrip)
{
	uint32_t mic = 0;
	uint16_t txf = 0;
	uint16_t rsy = 0;

	negotiate_v3_readback();
	sim_errc.mic_fail = 0x00ABCDEF;
	sim_errc.tx_chan_fail = 0x1234;
	sim_errc.link_resync = 0x5678;

	zassert_ok(remappr_radio_error_counters(&mic, &txf, &rsy));
	zassert_equal(mic, 0x00ABCDEF);
	zassert_equal(txf, 0x1234);
	zassert_equal(rsy, 0x5678);
}

ZTEST(radio_link_spi_glue, test_readback_degrades_on_v2_peer)
{
	uint32_t mic = 0;
	uint16_t txf = 0;
	uint16_t rsy = 0;

	/* A v2 coprocessor negotiates down and never sets CAP_READBACK, so the
	 * getters keep the graceful stubs (0 / -ENOTSUP) — the mixed-flash path. */
	dispatch_version(REMAPPR_SPI_LINK_VERSION_MIN, 2);
	zassert_true(remappr_radio_spi_test_negotiated());

	zassert_equal(remappr_radio_self_short_id(), 0);
	zassert_equal(remappr_radio_error_counters(&mic, &txf, &rsy), -ENOTSUP);
	zassert_equal(cap_n, 0, "no read-back verb should reach a v2 peer");
}

/* ---- radio settings forwarding (device-config plan, step 2) -------------- */

static void negotiate_caps(uint16_t caps)
{
	struct remappr_spi_link_version v = {
		.min = REMAPPR_SPI_LINK_VERSION_MIN,
		.max = REMAPPR_SPI_LINK_VERSION_MAX,
		.caps = caps,
	};
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n = remappr_spi_link_encode_version(buf, sizeof(buf), 0, &v);

	zassert_true(n > 0);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	remappr_radio_spi_test_dispatch(&f);
	zassert_true(remappr_radio_spi_test_negotiated());
}

static const struct remappr_radio_settings rs_sample = {
	.set = REMAPPR_RADIO_SET_KEEPALIVE | REMAPPR_RADIO_SET_BEACON_LOSS,
	.keepalive_ms = 30,
	.beacon_loss_ms = 900,
};

/* Assert captured frame @p i is SET_RADIO_CONFIG carrying @p want. */
static void expect_radio_cfg(size_t i, const struct remappr_radio_settings *want)
{
	struct remappr_spi_link_frame f;
	uint8_t pl[REMAPPR_RADIO_SETTINGS_LEN] = {0};

	if (want != NULL) {
		remappr_radio_settings_put(pl, want);
	}
	cap_get(i, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SET_RADIO_CONFIG, "frame %zu type", i);
	zassert_equal(f.len, REMAPPR_RADIO_SETTINGS_LEN);
	zassert_mem_equal(f.payload, pl, sizeof(pl));
}

ZTEST(radio_link_spi_glue, test_radio_cfg_sent_on_negotiation)
{
	zassert_ok(remappr_radio_apply_settings(&rs_sample));
	zassert_equal(cap_n, 0, "nothing goes out before the handshake");

	negotiate_caps(REMAPPR_SPI_LINK_CAP_READBACK | REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_equal(cap_n, 1);
	expect_radio_cfg(0, &rs_sample);

	/* The handshake is retried, so more VERSION replies can follow: the
	 * settings go out once per negotiation, not once per reply. */
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_equal(cap_n, 1);
}

ZTEST(radio_link_spi_glue, test_radio_cfg_defaults_then_changes)
{
	/* No config yet: the coprocessor still gets the defaults, so a main
	 * reboot without TBL_RADIO undoes settings a coprocessor kept. */
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_equal(cap_n, 1);
	expect_radio_cfg(0, NULL);

	zassert_ok(remappr_radio_apply_settings(&rs_sample));
	zassert_equal(cap_n, 2, "a change goes out at once");
	expect_radio_cfg(1, &rs_sample);

	zassert_ok(remappr_radio_apply_settings(NULL));
	zassert_equal(cap_n, 3);
	expect_radio_cfg(2, NULL);
}

ZTEST(radio_link_spi_glue, test_radio_cfg_not_sent_to_old_peer)
{
	negotiate_caps(REMAPPR_SPI_LINK_CAP_READBACK);
	zassert_ok(remappr_radio_apply_settings(&rs_sample));
	zassert_equal(cap_n, 0, "a peer without CAP_RADIO_CONFIG never sees the verb");
}

ZTEST(radio_link_spi_glue, test_radio_cfg_resent_after_coproc_reset)
{
	zassert_ok(remappr_radio_apply_settings(&rs_sample));
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	dispatch(REMAPPR_SPI_LINK_RESET_NOTIFY, NULL, 0);
	cap_n = 0;

	/* The rebooted coprocessor answers the re-sent VERSION. */
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_equal(cap_n, 1);
	expect_radio_cfg(0, &rs_sample);
}

/* ---- §5 role replay ------------------------------------------------------- */

#define ROLE_CLUSTER_MAIN 0x12U /* an opaque byte for this glue (node_election.h) */

/* @return how many captured frames are SET_ROLE carrying @p role. */
static size_t count_set_role(uint8_t role)
{
	size_t n = 0U;

	for (size_t i = 0; i < cap_n; i++) {
		struct remappr_spi_link_frame f;

		cap_get(i, &f);
		n += (f.type == REMAPPR_SPI_LINK_SET_ROLE && f.len == 1U &&
		      f.payload[0] == role) ? 1U : 0U;
	}
	return n;
}

/* The coprocessor keeps the role only in RAM: after it reboots, the dongle's
 * roster fell back to the paired default (STANDALONE_MAIN) for a cluster main,
 * until the next role change (bench, 2026-11-15: 0x12 -> 0x11). The role goes
 * out again with every negotiation, like the radio settings. */
ZTEST(radio_link_spi_glue, test_role_resent_after_coproc_reset)
{
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_ok(remappr_radio_set_role(ROLE_CLUSTER_MAIN));
	zassert_equal(count_set_role(ROLE_CLUSTER_MAIN), 1U, "sent at once");

	dispatch(REMAPPR_SPI_LINK_RESET_NOTIFY, NULL, 0);
	cap_n = 0;
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_equal(count_set_role(ROLE_CLUSTER_MAIN), 1U,
		      "the rebooted coprocessor gets the role again");

	/* A repeated VERSION reply in the same negotiation sends nothing more. */
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_equal(count_set_role(ROLE_CLUSTER_MAIN), 1U);
}

/* A role pushed while the coprocessor is still booting (the main's boot push)
 * can land before it listens; the negotiation that follows carries it. */
ZTEST(radio_link_spi_glue, test_role_set_before_negotiation_goes_out)
{
	(void)remappr_radio_set_role(ROLE_CLUSTER_MAIN);
	cap_n = 0;
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_equal(count_set_role(ROLE_CLUSTER_MAIN), 1U);
}

/* No role set: a negotiation sends none (the coprocessor keeps its default). */
ZTEST(radio_link_spi_glue, test_no_role_no_set_role)
{
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	for (size_t i = 0; i < cap_n; i++) {
		struct remappr_spi_link_frame f;

		cap_get(i, &f);
		zassert_not_equal(f.type, REMAPPR_SPI_LINK_SET_ROLE);
	}
}

ZTEST(radio_link_spi_glue, test_radio_cfg_out_of_range_refused)
{
	const struct remappr_radio_settings bad = {
		.set = REMAPPR_RADIO_SET_INPUT_REPEATS, .input_repeats = 9,
	};

	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	zassert_ok(remappr_radio_apply_settings(&rs_sample));
	cap_n = 0;
	zassert_equal(remappr_radio_apply_settings(&bad), -EINVAL);
	zassert_equal(cap_n, 0);

	/* The refused call left the previous settings in place. */
	dispatch(REMAPPR_SPI_LINK_RESET_NOTIFY, NULL, 0);
	cap_n = 0;
	negotiate_caps(REMAPPR_SPI_LINK_CAP_RADIO_CONFIG);
	expect_radio_cfg(0, &rs_sample);
}

ZTEST(radio_link_spi_glue, test_poll_ctrl_empty_yields_nothing)
{
	uint8_t buf[REMAPPR_RADIO_CTRL_MAX];

	/* No relayed frame staged: a non-blocking poll returns 0 (not an error). */
	zassert_equal(remappr_radio_poll_ctrl(buf, sizeof(buf)), 0);
}

ZTEST(radio_link_spi_glue, test_rx_frame_surfaces_relayed_ctrl)
{
	/* The coprocessor relays a decrypted §6 control request up as RX_FRAME with
	 * a REPORT_CTRL body; poll_ctrl must surface the verbatim 0xE2 frame for the
	 * dispatcher, then report empty once drained. */
	const uint8_t frame[] = {0xE2, 0x11, 0x22, 0x33, 0x44, 0x55};
	uint8_t pl[1 + sizeof(frame)];
	uint8_t buf[REMAPPR_RADIO_CTRL_MAX];

	pl[0] = REMAPPR_RADIO_REPORT_CTRL;
	memcpy(&pl[1], frame, sizeof(frame));
	dispatch(REMAPPR_SPI_LINK_RX_FRAME, pl, sizeof(pl));

	int n = remappr_radio_poll_ctrl(buf, sizeof(buf));

	zassert_equal(n, (int)sizeof(frame), "poll returned %d", n);
	zassert_mem_equal(buf, frame, sizeof(frame), NULL);

	/* Single-shot: the queue is empty again. */
	zassert_equal(remappr_radio_poll_ctrl(buf, sizeof(buf)), 0);
}

ZTEST(radio_link_spi_glue, test_rx_frame_without_ctrl_body_ignored)
{
	uint8_t buf[REMAPPR_RADIO_CTRL_MAX];

	/* An RX_FRAME whose report byte is not REPORT_CTRL surfaces nothing (the
	 * tier carries only relayed control today). */
	const uint8_t pl[] = {REMAPPR_RADIO_REPORT_KBD_STATE, 0x01, 0x02};

	dispatch(REMAPPR_SPI_LINK_RX_FRAME, pl, sizeof(pl));
	zassert_equal(remappr_radio_poll_ctrl(buf, sizeof(buf)), 0);
}
