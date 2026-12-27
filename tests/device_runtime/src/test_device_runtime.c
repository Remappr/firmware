// Pattern check: no GoF pattern (-) — rejected — plain ztest suite driving the runtime serve entry with a fake send callback
/*
 * Tests for the shared device runtime (subsys/remappr/device_runtime): the
 * control transports' one dispatch path and the system actions.
 *
 * The test plays a transport: it hands request frames to
 * remappr_device_runtime_control_serve() and collects what the runtime sends
 * back. Built twice (testcase.yaml): without control auth, and with it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/sys/byteorder.h>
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
static uint8_t sent[16][FRAME_CAP];
static size_t sent_len[16];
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

#if defined(CONFIG_REMAPPR_HOST_VALUES) /* manifest.conf: every namespace built */
#include <remappr/cluster_ns.h>
#include <remappr/host_values.h>

/* The manifest record of @p verb in namespace @p ns of a whole manifest. */
static bool manifest_has(const uint8_t *d, size_t len, uint8_t ns, uint8_t verb)
{
	for (size_t o = 0; o + 4U <= len; o += 4U + sys_get_le16(&d[o + 2])) {
		const uint8_t *v = &d[o + 4];

		if (sys_get_le16(&d[o]) != 1U || v[0] != ns) {
			continue;
		}
		for (uint16_t i = 0; i < sys_get_le16(&v[2]); i++) {
			if (v[4U + i * 4U] == verb) {
				return true;
			}
		}
	}
	return false;
}

/* The longest manifest the firmware can send, read whole through the runtime's
 * reply buffer: every namespace built and every op wired. The manifest only
 * tests the ops for NULL, so all-ones pointers wire each one, a later one too. */
ZTEST(device_runtime, test_fullest_manifest)
{
	static union {
		struct remappr_control_layer_ops layer;
		struct remappr_control_keymap_ops keymap;
		struct remappr_control_unicode_ops unicode;
		struct remappr_control_mouse_ops mouse;
		struct remappr_control_joystick_ops joystick;
		struct remappr_input_layout_ops input;
		struct remappr_control_sensor_ops sensor;
		struct remappr_control_rate_ops rate;
		struct remappr_control_host_ops host;
		struct remappr_control_cluster_ops cluster;
	} ops;
	static uint8_t full[ARRAY_SIZE(sent) * FRAME_CAP];
	void *const fn = &ops;
	size_t len = 0;

	memset(&ops, 0xFF, sizeof(ops));
	remappr_control_set_layer_ops(&ctrl, &ops.layer, NULL);
	remappr_control_set_keymap_ops(&ctrl, &ops.keymap, NULL);
	remappr_control_set_unicode_ops(&ctrl, &ops.unicode, NULL);
	remappr_control_set_mouse_ops(&ctrl, &ops.mouse, NULL);
	remappr_control_set_joystick_ops(&ctrl, &ops.joystick, NULL);
	remappr_control_set_input_ops(&ctrl, &ops.input, NULL);
	remappr_control_set_sensor_ops(&ctrl, &ops.sensor, NULL);
	remappr_control_set_rate_ops(&ctrl, &ops.rate, NULL);
	remappr_control_set_host_ops(&ctrl, &ops.host, NULL);
	remappr_control_set_cluster_ops(&ctrl, &ops.cluster, NULL);
	remappr_control_set_profiles(&ctrl, fn, fn, NULL);
	remappr_control_set_rgb_handler(&ctrl, fn, NULL);
	remappr_control_set_haptic_handler(&ctrl, fn, NULL);
	remappr_control_set_display_handler(&ctrl, fn, NULL);
	remappr_control_set_unpair(&ctrl, fn, NULL);
	remappr_control_set_diag_source(&ctrl, fn, NULL);
	remappr_control_set_err_counters_source(&ctrl, fn, NULL);
	remappr_control_set_cluster_diag_source(&ctrl, fn, NULL);

	serve_universal(REMAPPR_DEVICE_RUNTIME_USB, REMAPPR_CMD_GET_MANIFEST, 0U);

	/* As a host reassembles it: the bytes after each frame's tag and UCH. */
	zassert_between_inclusive(sent_count, 1U, ARRAY_SIZE(sent));
	for (unsigned int i = 0; i < sent_count; i++) {
		const size_t n = sent_len[i] - (1U + REMAPPR_UCH_LEN);

		memcpy(&full[len], &sent[i][1U + REMAPPR_UCH_LEN], n);
		len += n;
	}
	zassert_equal(full[2], REMAPPR_CTRL_OK, "the reply buffer holds the whole manifest");
	zassert_equal(sys_get_le16(&full[4]), len - REMAPPR_CONTROL_RESP_HDR_LEN, "complete");
	TC_PRINT("fullest manifest: %zu B reply, %u frames\n", 1U + REMAPPR_UCH_LEN + len,
		 sent_count);

	const uint8_t *d = &full[REMAPPR_CONTROL_RESP_HDR_LEN];
	static const uint8_t want[][2] = {
		{REMAPPR_NS_COMMON, REMAPPR_CMD_SET_REPORT_RATE},
		{REMAPPR_NS_COMMON, REMAPPR_CMD_FW_BEGIN},
		{REMAPPR_NS_KEYBOARD, REMAPPR_CMD_GET_KEY_LAYOUT},
		{REMAPPR_NS_MOUSE, REMAPPR_MOUSE_SET_DPI},
		{REMAPPR_NS_JOYSTICK, REMAPPR_JOYSTICK_GET_AXIS_STATE},
		{REMAPPR_NS_LIGHTING, REMAPPR_CMD_SET_RGB},
		{REMAPPR_NS_LIGHTING, REMAPPR_CMD_HAPTIC_PULSE},
		{REMAPPR_NS_LIGHTING, REMAPPR_CMD_SET_DISPLAY},
		{REMAPPR_NS_PROFILES, REMAPPR_CMD_SELECT_PROFILE},
		{REMAPPR_NS_INPUT, REMAPPR_INPUT_GET_INPUT_LAYOUT},
		{REMAPPR_NS_SENSOR, REMAPPR_SENSOR_GET_PROCEDURE_RESULT},
		{REMAPPR_NS_HOST, REMAPPR_HOST_SET_VALUE},
		{REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_PEER_PAIR},
		{REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_FORGET},
	};

	for (size_t i = 0; i < ARRAY_SIZE(want); i++) {
		zassert_true(manifest_has(d, len - REMAPPR_CONTROL_RESP_HDR_LEN, want[i][0],
					  want[i][1]),
			     "namespace 0x%02x lists verb 0x%02x", want[i][0], want[i][1]);
	}
}
#endif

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

/* Reads stay open with auth wired and no session. The cluster relay carries
 * universal frames only (test_cluster_relay_transport). */
ZTEST(device_runtime, test_reads_open_on_every_transport)
{
	for (int t = 0; t < REMAPPR_DEVICE_RUNTIME_TRANSPORTS; t++) {
		if (t == REMAPPR_DEVICE_RUNTIME_CLUSTER) {
			continue;
		}
		sent_count = 0;
		serve_legacy((enum remappr_device_runtime_transport)t,
			     REMAPPR_CMD_GET_DEVICE_INFO);
		zassert_equal(sent_count, 1U, "transport %d answered", t);
		zassert_equal(sent[0][2], REMAPPR_CTRL_OK, "transport %d read OK", t);
	}
}

/* §7.3: a frame off the cluster relay. Legacy frames get nothing; a universal
 * read is served; a plaintext write follows the node's own auth setting, as on
 * its USB (ruling 2026-12-16). 
 * Without the CLUSTER namespace nothing is served from it at all. */
ZTEST(device_runtime, test_cluster_relay_transport)
{
	sent_count = 0;
	serve_legacy(REMAPPR_DEVICE_RUNTIME_CLUSTER, REMAPPR_CMD_GET_DEVICE_INFO);
	zassert_equal(sent_count, 0U, "no legacy frames over the cluster relay");

	serve_universal(REMAPPR_DEVICE_RUNTIME_CLUSTER, REMAPPR_CMD_GET_DEVICE_INFO, 0x0002U);
	if (!IS_ENABLED(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)) {
		zassert_equal(sent_count, 0U, "no cluster relay in this image");
		return;
	}
	zassert_equal(sent_count, 1U, "a relayed read is served");
	zassert_equal(sent[0][1 + REMAPPR_UCH_LEN + 2], REMAPPR_CTRL_OK);

	sent_count = 0;
	serve_universal(REMAPPR_DEVICE_RUNTIME_CLUSTER, REMAPPR_CMD_WRITE_CONFIG_BEGIN, 0x0002U);
	zassert_equal(sent_count, 1U);
	if (IS_ENABLED(CONFIG_REMAPPR_CONTROL_AUTH)) {
		zassert_equal(sent[0][1 + REMAPPR_UCH_LEN + 2], REMAPPR_CTRL_ERR_AUTH,
			      "auth on: a plaintext write over the cluster relay is refused");
	} else {
		zassert_not_equal(sent[0][1 + REMAPPR_UCH_LEN + 2], REMAPPR_CTRL_ERR_AUTH,
				  "auth off: served as on the node's own USB");
	}
}

/* The system actions every node does the same way; the rest are the image's. */
ZTEST(device_runtime, test_system_actions)
{
	zassert_true(remappr_device_runtime_system_action(REMAPPR_SYS_BATTERY_SHOW),
		     "battery show is the runtime's");
	zassert_true(remappr_device_runtime_system_action(REMAPPR_SYS_UNPAIR),
		     "unpair is the runtime's");
	zassert_false(remappr_device_runtime_system_action(REMAPPR_SYS_PEER_PAIR),
		      "no peer link in this build: peer pairing is not built");
	zassert_false(remappr_device_runtime_system_action(REMAPPR_SYS_RESET),
		      "reset is the image's");
	zassert_equal(REMAPPR_DEVICE_RUNTIME_VERBS,
		      BIT(REMAPPR_SYS_BATTERY_SHOW) | BIT(REMAPPR_SYS_UNPAIR) |
			      BIT(REMAPPR_SYS_FACTORY_RESET),
		      "the verb mask lists the same ones");
	zassert_equal(remappr_device_runtime_unpair(), -ENOTSUP,
		      "no radio link in this build: nothing to forget");
}

#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

static int count_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		    void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(read_cb);
	ARG_UNUSED(cb_arg);
	if (len > 0U) {
		(*(int *)param)++;
	}
	return 0;
}

static int count(const char *tree)
{
	int n = 0;

	(void)settings_load_subtree_direct(tree, count_cb, &n);
	return n;
}

/* F7-Q8: FACTORY_RESET wipes every remappr and BLE setting, not the update state. */
ZTEST(device_runtime, test_factory_wipe)
{
	static const char *const wiped[] = {
		"remappr/cluster/id", "remappr/cluster/key", "remappr/cluster/side",
		"remappr/dev/bond",   "remappr/peer/bond",   "remappr/cauth/host/0",
		"remappr/bond/1",     "bt/keys/aabbccddeeff0", "bt/id",
	};
	const uint8_t v[4] = {1, 2, 3, 4};

	zassert_ok(settings_subsys_init());
	for (size_t i = 0; i < ARRAY_SIZE(wiped); i++) {
		zassert_ok(settings_save_one(wiped[i], v, sizeof(v)));
	}
	zassert_ok(settings_save_one("rfw/xfer", v, sizeof(v)));
	zassert_equal(count("remappr"), 7);
	zassert_equal(count("bt"), 2);

	zassert_ok(remappr_device_runtime_factory_wipe());
	zassert_equal(count("remappr"), 0, "every remappr setting is gone");
	zassert_equal(count("bt"), 0, "BLE bonds are gone");
	zassert_equal(count("rfw"), 1, "the firmware-update state stays");
	zassert_ok(remappr_device_runtime_factory_wipe(), "nothing left: still fine");
}
#endif

/* ---- the input callback's side of an image's queue ---- */

struct in_evt {
	uint16_t code;
	uint8_t value;
};

K_MSGQ_DEFINE(in_msgq, sizeof(struct in_evt), 2, 2);
static ATOMIC_DEFINE(in_lost, 40);
static struct remappr_device_runtime_input in = {
	.msgq = &in_msgq,
	.lost = in_lost,
};

static bool in_put(uint16_t code, int held, bool pressed)
{
	const struct in_evt e = {.code = code, .value = pressed};

	return remappr_device_runtime_input_put(&in, &e, held, pressed);
}

static void in_reset(void)
{
	k_msgq_purge(&in_msgq);
	while (remappr_device_runtime_input_take_lost(&in, 40) >= 0) {
	}
	atomic_set(&in.drops, 0);
}

ZTEST(device_runtime, test_input_put_queues_in_order)
{
	struct in_evt e;

	in_reset();
	zassert_true(in_put(7, 7, true), "queued");
	zassert_true(in_put(7, 7, false), "queued");
	zassert_ok(k_msgq_get(&in_msgq, &e, K_NO_WAIT));
	zassert_equal(e.value, 1, "press first");
	zassert_ok(k_msgq_get(&in_msgq, &e, K_NO_WAIT));
	zassert_equal(e.value, 0, "then release");
	zassert_equal(remappr_device_runtime_input_take_lost(&in, 40), -1, "nothing owed");
}

/* A release that finds the queue full is owed, not lost: the loop gets it
 * back once, by index, across a word boundary of the bitmap too. */
ZTEST(device_runtime, test_full_queue_owes_the_release)
{
	in_reset();
	zassert_true(in_put(1, 1, true), "fills slot 1");
	zassert_true(in_put(2, 2, true), "fills slot 2");

	zassert_false(in_put(3, 3, false), "queue full");
	zassert_false(in_put(35, 35, false), "queue full, second bitmap word");
	zassert_equal(atomic_get(&in.drops), 0, "an owed release is not a drop");

	zassert_equal(remappr_device_runtime_input_take_lost(&in, 40), 3, "first owed");
	zassert_equal(remappr_device_runtime_input_take_lost(&in, 40), 35, "second owed");
	zassert_equal(remappr_device_runtime_input_take_lost(&in, 40), -1, "paid once each");
}

/* The input went down again before the loop paid the release: releasing it
 * now would lift a key the user is holding. */
ZTEST(device_runtime, test_press_again_clears_the_owed_release)
{
	struct in_evt e;

	in_reset();
	(void)in_put(1, 1, true);
	(void)in_put(2, 2, true);
	zassert_false(in_put(5, 5, false), "release owed");

	zassert_ok(k_msgq_get(&in_msgq, &e, K_NO_WAIT)); /* the loop drains one */
	zassert_true(in_put(5, 5, true), "pressed again, queued");
	zassert_equal(remappr_device_runtime_input_take_lost(&in, 40), -1,
		      "no release owed for an input that is down");
}

/* Presses and events with no held state are dropped and counted; a take
 * limited to fewer inputs does not reach past them. */
ZTEST(device_runtime, test_full_queue_drops_and_counts_the_rest)
{
	in_reset();
	(void)in_put(1, 1, true);
	(void)in_put(2, 2, true);

	zassert_false(in_put(9, 9, true), "a press is dropped");
	zassert_false(in_put(100, -1, false), "a motion sample is dropped");
	zassert_equal(atomic_get(&in.drops), 2, "both counted");
	zassert_equal(remappr_device_runtime_input_take_lost(&in, 40), -1, "neither is owed");

	zassert_false(in_put(20, 20, false), "release owed at 20");
	zassert_equal(remappr_device_runtime_input_take_lost(&in, 10), -1,
		      "not among the first 10 inputs");
	zassert_equal(remappr_device_runtime_input_take_lost(&in, 40), 20, "still owed");
}

ZTEST(device_runtime, test_input_without_held_inputs)
{
	static struct remappr_device_runtime_input plain = {.msgq = &in_msgq};
	const struct in_evt e = {.code = 1};

	in_reset();
	zassert_true(remappr_device_runtime_input_put(&plain, &e, 3, false), "queued");
	(void)remappr_device_runtime_input_put(&plain, &e, 3, false);
	zassert_false(remappr_device_runtime_input_put(&plain, &e, 3, false),
		      "full: dropped, no bitmap to owe it in");
	zassert_equal(atomic_get(&plain.drops), 1, "counted");
	zassert_equal(remappr_device_runtime_input_take_lost(&plain, 40), -1, "nothing owed");
}

ZTEST_SUITE(device_runtime, NULL, NULL, before, NULL, NULL);
