// Pattern check: no GoF pattern (-) — rejected — plain ztest suite driving the runtime serve entry with a fake send callback
/*
 * Tests for the shared device runtime (subsys/remappr/device_runtime): the
 * control transports' one dispatch path and the system actions.
 *
 * The test plays a transport: it hands request frames to
 * remappr_device_runtime_control_serve() and collects what the runtime sends
 * back. Built twice (testcase.yaml): without control auth, and with it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <remappr/behavior_table.h>
#include <remappr/config_store.h>
#include <remappr/control.h>
#include <remappr/device_runtime.h>

#define SLOT_SZ   1024
#define FRAME_CAP 64U

/* ---- RAM-backed config store (mirrors tests/control) ---- */
static uint8_t ram[REMAPPR_CONFIG_SLOTS][SLOT_SZ];
static uint8_t scratch[SLOT_SZ];
static struct remappr_config_store store;

static int r_read(void *c, uint8_t s, uint32_t o, void *d, size_t n)
{
	ARG_UNUSED(c);
	memcpy(d, &ram[s][o], n);
	return 0;
}

static int r_erase(void *c, uint8_t s)
{
	ARG_UNUSED(c);
	memset(ram[s], 0xFF, SLOT_SZ);
	return 0;
}

static int r_write(void *c, uint8_t s, uint32_t o, const void *d, size_t n)
{
	ARG_UNUSED(c);
	memcpy(&ram[s][o], d, n);
	return 0;
}

static const struct remappr_flash_backend be = {
	.slot_size = SLOT_SZ, .read = r_read, .erase = r_erase, .write = r_write,
};

static struct remappr_control ctrl;

static int activate(void *user, const uint8_t *blob, size_t len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return 0;
}

/* ---- the fake transport's TX ---- */
static uint8_t sent[8][FRAME_CAP];
static size_t sent_len[8];
static unsigned int sent_count;

static int fake_send(const uint8_t *frame, size_t len)
{
	zassert_true(len <= FRAME_CAP, "a reply frame fits the transport (%zu)", len);
	if (sent_count < ARRAY_SIZE(sent)) {
		memcpy(sent[sent_count], frame, len);
		sent_len[sent_count] = len;
	}
	sent_count++;
	return 0;
}

static void fresh_core(void)
{
	static const struct remappr_device_info info = {
		.schema_version = 2, .fw_major = 0, .fw_minor = 1, .hw_rev = 1,
	};

	memset(ram, 0xFF, sizeof(ram));
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	remappr_control_init(&ctrl, &info, &store, activate, NULL);
	sent_count = 0;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	fresh_core();
	remappr_device_runtime_control_attach(&ctrl, false);
}

/* A legacy (flat) request: cmd | seq | arg_len LE. */
static void serve_legacy(enum remappr_device_runtime_transport from, uint8_t cmd)
{
	const uint8_t req[4] = {cmd, 0x42, 0, 0};

	remappr_device_runtime_control_serve(from, req, sizeof(req), fake_send);
}

/* A plaintext universal request [0xE2][UCH][inner] for @p target. */
static void serve_universal(enum remappr_device_runtime_transport from, uint8_t cmd,
			    uint16_t target)
{
	uint8_t req[1 + REMAPPR_UCH_LEN + 4] = {
		REMAPPR_CONTROL_UNIVERSAL_TAG,
		REMAPPR_UCH_VERSION,
		REMAPPR_NS_COMMON,
		0,    /* flags */
		7,    /* request_id */
		(uint8_t)(target & 0xFF), (uint8_t)(target >> 8),
		0, 0, /* reserved */
		cmd, 0x42, 0, 0,
	};

	remappr_device_runtime_control_serve(from, req, sizeof(req), fake_send);
}

ZTEST(device_runtime, test_legacy_read_is_one_frame)
{
	serve_legacy(REMAPPR_DEVICE_RUNTIME_USB, REMAPPR_CMD_GET_DEVICE_INFO);

	zassert_equal(sent_count, 1U, "one reply frame");
	zassert_equal(sent[0][0], REMAPPR_CMD_GET_DEVICE_INFO, "echoes the command");
	zassert_equal(sent[0][1], 0x42, "echoes the sequence");
	zassert_equal(sent[0][2], REMAPPR_CTRL_OK, "status OK");
}

ZTEST(device_runtime, test_universal_reply_is_universal_framed)
{
	serve_universal(REMAPPR_DEVICE_RUNTIME_USB, REMAPPR_CMD_GET_DEVICE_INFO, 0U);

	zassert_true(sent_count >= 1U, "a reply went out");
	zassert_equal(sent[0][0], REMAPPR_CONTROL_UNIVERSAL_TAG, "universal reply");
	zassert_equal(sent[0][4], 7, "the reply carries the request id");
}

/* A manifest outgrows one frame: the runtime sends it as a FRAG chain of
 * transport-sized frames instead of truncating it. */
ZTEST(device_runtime, test_oversized_universal_reply_is_fragmented)
{
	serve_universal(REMAPPR_DEVICE_RUNTIME_USB, REMAPPR_CMD_GET_MANIFEST, 0U);

	zassert_true(sent_count > 1U, "the manifest spans frames (%u)", sent_count);
	for (unsigned int i = 0; i < MIN(sent_count, ARRAY_SIZE(sent)); i++) {
		zassert_equal(sent[i][0], REMAPPR_CONTROL_UNIVERSAL_TAG, "frame %u", i);
		zassert_equal(sent[i][4], 7, "frame %u carries the request id", i);
	}
}

/* Only the relay leg may address a node by its short-id: the dongle routed the
 * frame here and the radio session vouches for it. The same frame straight
 * from USB is not for this device. */
ZTEST(device_runtime, test_target_node_only_from_the_relay)
{
	const size_t status = 1U + REMAPPR_UCH_LEN + 2U;

	serve_universal(REMAPPR_DEVICE_RUNTIME_RELAY, REMAPPR_CMD_GET_DEVICE_INFO, 0x1234U);
	zassert_equal(sent_count, 1U, "the relayed frame is answered");
	zassert_equal(sent[0][status], REMAPPR_CTRL_OK, "relayed target accepted");

	sent_count = 0;
	serve_universal(REMAPPR_DEVICE_RUNTIME_USB, REMAPPR_CMD_GET_DEVICE_INFO, 0x1234U);
	zassert_true(sent_count == 0U || sent[0][status] != REMAPPR_CTRL_OK,
		     "a direct frame for another node is not served as ours");
}

ZTEST(device_runtime, test_nothing_served_for_bad_input)
{
	const uint8_t req[4] = {REMAPPR_CMD_GET_DEVICE_INFO, 1, 0, 0};

	remappr_device_runtime_control_serve(REMAPPR_DEVICE_RUNTIME_USB, req, 0U, fake_send);
	remappr_device_runtime_control_serve(REMAPPR_DEVICE_RUNTIME_TRANSPORTS, req,
					     sizeof(req), fake_send);
	zassert_equal(sent_count, 0U, "no reply to an empty frame or an unknown transport");

	remappr_device_runtime_control_poll(); /* no transport compiled: a no-op */
	zassert_equal(sent_count, 0U, "nothing queued, nothing sent");
}

/* A mutating verb in plaintext: refused once the runtime has wired control
 * auth into the core (a release build), served as before without it. */
ZTEST(device_runtime, test_plaintext_write_follows_the_auth_build)
{
	serve_legacy(REMAPPR_DEVICE_RUNTIME_USB, REMAPPR_CMD_WRITE_CONFIG_BEGIN);

	zassert_equal(sent_count, 1U, "one reply frame");
	if (IS_ENABLED(CONFIG_REMAPPR_CONTROL_AUTH)) {
		zassert_equal(sent[0][2], REMAPPR_CTRL_ERR_AUTH, "gated without a session");
	} else {
		zassert_not_equal(sent[0][2], REMAPPR_CTRL_ERR_AUTH, "no auth in this build");
	}

	sent_count = 0;
	serve_universal(REMAPPR_DEVICE_RUNTIME_RELAY, REMAPPR_CMD_WRITE_CONFIG_BEGIN, 0x1234U);
	zassert_equal(sent_count, 1U, "one reply frame over the relay");
	if (IS_ENABLED(CONFIG_REMAPPR_CONTROL_AUTH)) {
		zassert_equal(sent[0][1 + REMAPPR_UCH_LEN + 2], REMAPPR_CTRL_ERR_AUTH,
			      "the relay does not bypass auth");
	}
}

/* Reads stay open with auth wired and no session. */
ZTEST(device_runtime, test_reads_open_on_every_transport)
{
	for (int t = 0; t < REMAPPR_DEVICE_RUNTIME_TRANSPORTS; t++) {
		sent_count = 0;
		serve_legacy((enum remappr_device_runtime_transport)t,
			     REMAPPR_CMD_GET_DEVICE_INFO);
		zassert_equal(sent_count, 1U, "transport %d answered", t);
		zassert_equal(sent[0][2], REMAPPR_CTRL_OK, "transport %d read OK", t);
	}
}

/* The system actions every node does the same way; the rest are the image's. */
ZTEST(device_runtime, test_system_actions)
{
	zassert_true(remappr_device_runtime_system_action(REMAPPR_SYS_BATTERY_SHOW),
		     "battery show is the runtime's");
	zassert_true(remappr_device_runtime_system_action(REMAPPR_SYS_UNPAIR),
		     "unpair is the runtime's");
	zassert_false(remappr_device_runtime_system_action(REMAPPR_SYS_RESET),
		      "reset is the image's");
	zassert_equal(remappr_device_runtime_unpair(), -ENOTSUP,
		      "no radio link in this build: nothing to forget");
}

ZTEST_SUITE(device_runtime, NULL, NULL, before, NULL, NULL);
