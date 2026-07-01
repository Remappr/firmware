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
 * SPDX-License-Identifier: Apache-2.0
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
bool remappr_radio_spi_test_negotiated(void);
uint16_t remappr_radio_spi_test_credit(uint8_t cls);

/* ---- uplink capture (the coprocessor side of the bus) -------------------- */

#define CAP_MAX 8
static uint8_t cap_buf[CAP_MAX][REMAPPR_SPI_LINK_FRAME_MAX];
static size_t cap_n;

static int radio_emul_io(const struct emul *target, const struct spi_config *config,
			 const struct spi_buf_set *tx, const struct spi_buf_set *rx)
{
	ARG_UNUSED(target);
	ARG_UNUSED(config);

	if (tx != NULL && tx->count >= 1 && tx->buffers[0].buf != NULL && cap_n < CAP_MAX) {
		size_t len = MIN(tx->buffers[0].len, sizeof(cap_buf[0]));

		memcpy(cap_buf[cap_n++], tx->buffers[0].buf, len);
	}
	/* The glue never reads in these tests (no rx thread); stay quiet anyway. */
	if (rx != NULL && rx->count >= 1 && rx->buffers[0].buf != NULL) {
		memset(rx->buffers[0].buf, REMAPPR_SPI_LINK_NOP, rx->buffers[0].len);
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
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	remappr_radio_spi_test_reset();
	cap_n = 0;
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

	dispatch(REMAPPR_SPI_LINK_LINK_CONNECTED, NULL, 0);
	zassert_true(remappr_radio_ready());
	cap_n = 0; /* only look at what RESET_NOTIFY itself emits */

	dispatch(REMAPPR_SPI_LINK_RESET_NOTIFY, NULL, 0);

	zassert_false(remappr_radio_ready(), "reset must drop the link");
	zassert_equal(cap_n, 2, "reset should re-issue SET_MODE + SESSION_RESUME");

	cap_get(0, &f);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SET_MODE);
	zassert_equal(f.len, 1);
	zassert_equal(f.payload[0], REMAPPR_SPI_LINK_MODE_2G4);

	cap_get(1, &f);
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

	(void)remappr_radio_submit_nkro(nkro);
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

	(void)remappr_radio_submit_nkro(nkro);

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
	/* The coprocessor owns the bond identity; the main MCU reports 0. */
	zassert_equal(remappr_radio_self_short_id(), 0);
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
