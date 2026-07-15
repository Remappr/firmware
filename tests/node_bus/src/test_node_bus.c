/*
 * node_bus subsystem integration tests on uart_emul. The test process plays the
 * peer: it injects received frames with uart_emul_put_rx_data() and reads the
 * firmware's transmitted frames with uart_emul_get_tx_data(), exercising the
 * join handshake, input forwarding and heartbeat-loss departure (rule 21).
 *
 * Two scenarios (testcase.yaml): MAIN=y drives the main-side join FSM; MAIN=n
 * drives the child responder + upstream input forwarding.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <string.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/node_election.h>
#include <remappr/node_timesync.h>
#include <remappr/config_sync.h>
#if defined(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
#include <remappr/config_blob.h>
#endif

#define NB_UART DEVICE_DT_GET(DT_NODELABEL(nb_uart))

/* ---- captured input sink ------------------------------------------------- */

static struct remappr_input_event sink_evs[16];
static volatile uint8_t sink_count;

static void on_input(const struct remappr_input_event *ev, void *user)
{
	ARG_UNUSED(user);
	if (sink_count < ARRAY_SIZE(sink_evs)) {
		sink_evs[sink_count++] = *ev;
	}
}

/* ---- TX frame parsing ---------------------------------------------------- */

/* Drain everything the firmware has transmitted and report whether a CONTROL
 * frame of @p type appears among the delimiter-separated frames. */
static bool tx_has_control(uint8_t type)
{
	uint8_t raw[512];
	uint32_t n = uart_emul_get_tx_data(NB_UART, raw, sizeof(raw));
	size_t start = 0;
	bool found = false;

	for (size_t i = 0; i < n; i++) {
		if (raw[i] != REMAPPR_FRAME_DELIMITER) {
			continue;
		}
		if (i > start) {
			uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
			struct remappr_ctrl_header h;
			const uint8_t *pl;

			if (remappr_ctrl_deframe(&raw[start], i - start, scratch,
						 sizeof(scratch), &h, &pl) ==
			    REMAPPR_NP_OK && h.type == type) {
				found = true;
			}
		}
		start = i + 1;
	}
	return found;
}

/* Drain TX and copy the payload of the first CONTROL frame of @p type. */
__maybe_unused static bool tx_get_control(uint8_t type, uint8_t *out,
					  uint16_t *out_len)
{
	uint8_t raw[512];
	uint32_t n = uart_emul_get_tx_data(NB_UART, raw, sizeof(raw));
	size_t start = 0;

	for (size_t i = 0; i < n; i++) {
		if (raw[i] != REMAPPR_FRAME_DELIMITER) {
			continue;
		}
		if (i > start) {
			uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
			struct remappr_ctrl_header h;
			const uint8_t *pl;

			if (remappr_ctrl_deframe(&raw[start], i - start, scratch,
						 sizeof(scratch), &h, &pl) ==
			    REMAPPR_NP_OK && h.type == type) {
				memcpy(out, pl, h.len);
				*out_len = h.len;
				return true;
			}
		}
		start = i + 1;
	}
	return false;
}

/* ---- peer frame injection ------------------------------------------------ */

static void inject_control(uint8_t type, uint16_t src, const uint8_t *pl,
			   uint16_t len)
{
	struct remappr_ctrl_header h = {
		.len = len,
		.type = type,
		.src = src,
		.dst = REMAPPR_CTRL_BROADCAST,
		.hop_limit = 8,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int n = remappr_ctrl_frame(&h, len ? pl : NULL, frame, sizeof(frame));

	zassert_true(n > 0, "peer control frame build failed (%d)", n);
	uart_emul_put_rx_data(NB_UART, frame, (size_t)n);
}

__maybe_unused static void inject_hello(uint16_t src)
{
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		.caps = 0,
		.port_count = 1,
		.max_baud = 1000000,
		.uid_len = 4,
		.uid = {0xDE, 0xAD, 0xBE, 0xEF},
	};
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_hello_encode(&hello, pl, sizeof(pl));

	zassert_true(n > 0, "hello encode failed (%d)", n);
	inject_control(REMAPPR_PKT_HELLO, src, pl, (uint16_t)n);
}

/* ---- shared setup -------------------------------------------------------- */

static void *nb_setup(void)
{
	sink_count = 0;
	remappr_node_bus_set_input_sink(on_input, NULL);
	zassert_ok(remappr_node_bus_init(), "node_bus init failed");
	zassert_equal(remappr_node_bus_port_count(), 1, "expected 1 port");
	return NULL;
}

#if defined(CONFIG_REMAPPR_NODE_BUS_ELECTION)

/* ---- election (§6) over the emulated bus --------------------------------- */

static void inject_beacon(uint16_t epoch, uint16_t root)
{
	struct remappr_beacon b = {.epoch = epoch, .root = root, .depth = 0};
	uint8_t pl[REMAPPR_BEACON_WIRE];
	int n = remappr_beacon_encode(&b, pl, sizeof(pl));

	zassert_true(n > 0, "beacon encode failed (%d)", n);
	inject_control(REMAPPR_PKT_ROLE_ANNOUNCE, root, pl, (uint16_t)n);
}

/* A lone USB node campaigns once the candidacy window elapses, wins
 * uncontested, and floods a beacon; a higher-epoch beacon from a stronger root
 * then supersedes it (single linear test — the node_bus FSM is a singleton). */
ZTEST(node_bus_election, test_campaign_then_demote)
{
	k_sleep(K_MSEC(250));
	/* tx_has_control() drains the emul TX FIFO, so check one type per drain. */
	zassert_true(tx_has_control(REMAPPR_PKT_ELECTION_OFFER),
		     "node did not broadcast an ELECTION_OFFER");
	zassert_true(remappr_node_bus_is_main(),
		     "uncontested node did not become main");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_CLUSTER_MAIN,
		     "role should be CLUSTER_MAIN");
	/* The main beacons every heartbeat period — wait for a fresh one. */
	k_sleep(K_MSEC(80));
	zassert_true(tx_has_control(REMAPPR_PKT_ROLE_ANNOUNCE),
		     "elected main did not flood a beacon");

	/* A beacon from another root in a much higher epoch wins (§6). */
	inject_beacon(0xF000, 9);
	k_sleep(K_MSEC(80));
	zassert_false(remappr_node_bus_is_main(),
		      "node did not demote to the stronger main");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_FOLLOWER,
		     "demoted node should be a FOLLOWER");
}

ZTEST_SUITE(node_bus_election, NULL, nb_setup, NULL, NULL, NULL);

#elif defined(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)

/* ---- config replication (§19) over the emulated bus ---------------------- */

#include "blob_builder.h" /* bb_* from tests/config_blob/src (see CMakeLists) */

/* A minimal valid config blob carrying config_version = ver. */
static void cfg_build_blob(struct bb *b, uint32_t ver)
{
	static const uint16_t binds[2] = {0, 0};

	bb_init(b);
	bb_layer(b, 1, 2, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 2);
	bb_finalize(b, 2, 1, ver);
}

/* A peer HEARTBEAT advertising a config identity (version, crc32). */
static void cfg_send_heartbeat(uint16_t src, uint32_t version, uint32_t crc)
{
	uint8_t pl[8] = {
		(uint8_t)version, (uint8_t)(version >> 8),
		(uint8_t)(version >> 16), (uint8_t)(version >> 24),
		(uint8_t)crc, (uint8_t)(crc >> 8),
		(uint8_t)(crc >> 16), (uint8_t)(crc >> 24),
	};
	inject_control(REMAPPR_PKT_HEARTBEAT, src, pl, sizeof(pl));
}

#if defined(CONFIG_REMAPPR_NODE_BUS_MAIN)

/* The authoritative main serves its blob to a stale child and only reaches
 * READY once that child reports back the matching crc (we play the child). */
ZTEST(node_bus_config_sync, test_main_serves_and_converges)
{
	struct bb blob;
	struct remappr_blob_header hdr;

	cfg_build_blob(&blob, 2);
	zassert_equal(remappr_blob_validate(blob.buf, blob.len, &hdr),
		      REMAPPR_CONFIG_OK, "built test blob is invalid");
	zassert_ok(remappr_node_bus_load_config(blob.buf, blob.len),
		   "main failed to load its config");
	zassert_equal(remappr_node_bus_config_version(), 2, "main version");

	/* Drive the main join: HELLO, assign, child-initiated time sync. */
	k_sleep(K_MSEC(120));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO), "main did not HELLO");
	inject_hello(7);
	k_sleep(K_MSEC(40));
	zassert_true(tx_has_control(REMAPPR_PKT_NODE_INFO), "main did not assign");

	struct remappr_sync_req sreq = {.t1 = 1000};
	uint8_t sb[REMAPPR_SYNC_REQ_WIRE];
	int sn = remappr_sync_req_encode(&sreq, sb, sizeof(sb));

	inject_control(REMAPPR_PKT_TIME_SYNC, 7, sb, (uint16_t)sn);
	k_sleep(K_MSEC(40));

	/* We advertise a stale config (v0) -> the main wants to sync us. */
	cfg_send_heartbeat(7, 0, 0);
	k_sleep(K_MSEC(40));

	/* We pull: REQ at offset 0; the main answers with a CHUNK of its blob. */
	struct remappr_cfgsync_req req = {
		.version = 2, .offset = 0,
		.max_len = REMAPPR_CFGSYNC_CHUNK_MAX_DATA,
	};
	uint8_t rb[REMAPPR_CFGSYNC_REQ_WIRE];
	int rn = remappr_cfgsync_req_encode(&req, rb, sizeof(rb));

	inject_control(REMAPPR_PKT_CONFIG_SYNC, 7, rb, (uint16_t)rn);
	k_sleep(K_MSEC(40));

	uint8_t cbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t clen = 0;
	zassert_true(tx_get_control(REMAPPR_PKT_CONFIG_SYNC, cbuf, &clen),
		     "main did not serve a config chunk");

	struct remappr_cfgsync_chunk chunk;
	zassert_equal(remappr_cfgsync_chunk_decode(cbuf, clen, &chunk),
		      REMAPPR_NP_OK, "served chunk decode");
	zassert_equal(chunk.version, 2, "served version");
	zassert_equal(chunk.offset, 0, "served offset");
	zassert_equal(chunk.total_len, blob.len, "served total_len");
	zassert_equal(chunk.blob_crc, hdr.crc32, "served blob_crc");
	zassert_mem_equal(chunk.data, blob.buf, chunk.len, "served bytes");

	/* Reporting the matching crc lets the main's join FSM reach READY. */
	cfg_send_heartbeat(7, 2, hdr.crc32);
	k_sleep(K_MSEC(40));
	zassert_true(remappr_node_bus_port_ready(0),
		     "main did not converge to READY after replication");
}

#else /* child role */

/* Drive the child to READY: HELLO, short-id assign, then the §23 PTP exchange. */
static void cfg_drive_child_ready(uint16_t my_id)
{
	inject_hello(0);
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO), "no HELLO reply");

	uint8_t assign[4] = {(uint8_t)my_id, (uint8_t)(my_id >> 8), 1, 0};
	inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(40));

	uint8_t reqbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t reqlen = 0;
	zassert_true(tx_get_control(REMAPPR_PKT_TIME_SYNC, reqbuf, &reqlen),
		     "no SYNC_REQ from child");

	struct remappr_sync_req sreq;
	zassert_equal(remappr_sync_req_decode(reqbuf, reqlen, &sreq),
		      REMAPPR_NP_OK, "SYNC_REQ decode");

	struct remappr_sync_resp sresp = {
		.t1 = sreq.t1, .t2 = sreq.t1 + 50, .t3 = sreq.t1 + 60,
	};
	uint8_t srbuf[REMAPPR_SYNC_RESP_WIRE];
	int sn = remappr_sync_resp_encode(&sresp, srbuf, sizeof(srbuf));

	inject_control(REMAPPR_PKT_TIME_SYNC, 0, srbuf, (uint16_t)sn);
	k_sleep(K_MSEC(40));
	zassert_true(remappr_node_bus_port_ready(0), "child not READY");
}

/* A child holding no config pulls its parent's newer blob and adopts it. */
ZTEST(node_bus_config_sync, test_child_pulls_stale_config)
{
	cfg_drive_child_ready(3);
	zassert_equal(remappr_node_bus_config_version(), 0,
		      "child should start with no config");

	struct bb blob;
	struct remappr_blob_header hdr;

	cfg_build_blob(&blob, 2);
	zassert_equal(remappr_blob_validate(blob.buf, blob.len, &hdr),
		      REMAPPR_CONFIG_OK, "built test blob is invalid");

	/* Parent advertises v2 -> the child detects it is stale and pulls. */
	cfg_send_heartbeat(0, hdr.config_version, hdr.crc32);
	k_sleep(K_MSEC(40));

	uint8_t reqbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t reqlen = 0;
	zassert_true(tx_get_control(REMAPPR_PKT_CONFIG_SYNC, reqbuf, &reqlen),
		     "child did not request a config pull");

	struct remappr_cfgsync_req req;
	zassert_equal(remappr_cfgsync_req_decode(reqbuf, reqlen, &req),
		      REMAPPR_NP_OK, "pull REQ decode");
	zassert_equal(req.offset, 0, "first pull request starts at offset 0");

	/* Answer with a single CHUNK carrying the whole blob. */
	struct remappr_cfgsync_chunk chunk = {
		.version = hdr.config_version,
		.offset = 0,
		.total_len = blob.len,
		.blob_crc = hdr.crc32,
		.len = (uint16_t)blob.len,
		.data = blob.buf,
	};
	uint8_t cbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	int cn = remappr_cfgsync_chunk_encode(&chunk, cbuf, sizeof(cbuf));

	zassert_true(cn > 0, "chunk encode failed (%d)", cn);
	inject_control(REMAPPR_PKT_CONFIG_SYNC, 0, cbuf, (uint16_t)cn);
	k_sleep(K_MSEC(60));

	/* The child stages + commits the blob into its store and adopts it. */
	zassert_equal(remappr_node_bus_config_version(), hdr.config_version,
		      "child did not adopt the pulled version");
	zassert_equal(remappr_node_bus_config_crc(), hdr.crc32,
		      "child did not adopt the pulled crc");
}

#endif /* CONFIG_REMAPPR_NODE_BUS_MAIN (config-sync role) */

ZTEST_SUITE(node_bus_config_sync, NULL, nb_setup, NULL, NULL, NULL);

#elif defined(CONFIG_REMAPPR_NODE_BUS_MAIN)

/* The peer config hash advertised in heartbeats — must match the main's local
 * hash (0 in M4) for the join FSM to reach READY without a CONFIG_SYNC pull. */
static void inject_heartbeat(uint16_t src, uint32_t hash)
{
	uint8_t pl[4] = {
		(uint8_t)hash, (uint8_t)(hash >> 8),
		(uint8_t)(hash >> 16), (uint8_t)(hash >> 24),
	};
	inject_control(REMAPPR_PKT_HEARTBEAT, src, pl, sizeof(pl));
}

static void inject_input(uint16_t src, uint16_t input_id, bool pressed)
{
	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_KEY,
		.pressed = pressed,
		.src = (uint8_t)src,
		.input_id = input_id,
	};
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
	int n = remappr_input_event_frame(&ev, frame, sizeof(frame));

	zassert_true(n > 0, "input frame build failed (%d)", n);
	uart_emul_put_rx_data(NB_UART, frame, (size_t)n);
}

/* Walk the main from detect through HELLO/assign/time-sync/config-check to
 * READY by playing the child's half of the handshake. */
static void drive_main_to_ready(uint16_t child)
{
	/* Detect was auto-asserted at init (no DETECT gpio); the main debounces
	 * then emits HELLO. */
	k_sleep(K_MSEC(120));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO),
		     "main did not send HELLO after detect");

	inject_hello(child);
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_NODE_INFO),
		     "main did not assign a short-id");

	/* Child echoes TIME_SYNC -> sync complete; then heartbeats its config
	 * hash -> config check passes -> READY. */
	inject_control(REMAPPR_PKT_TIME_SYNC, child, (uint8_t[]){0, 0, 0, 0}, 4);
	k_sleep(K_MSEC(40));
	inject_heartbeat(child, 0);
	k_sleep(K_MSEC(40));

	zassert_true(remappr_node_bus_port_ready(0),
		     "main port did not reach READY");
}

/* One linear lifecycle: join -> forward input -> heartbeat-loss departure with
 * synthesized release. Single test so the persistent node_bus thread + FSM see
 * a deterministic sequence (the join handshake only happens once). */
ZTEST(node_bus_main, test_join_forward_and_departure)
{
	const uint16_t child = 7;

	drive_main_to_ready(child);

	/* A forwarded key press from the child is consumed and delivered. */
	sink_count = 0;
	inject_input(child, 0x0102, true);
	k_sleep(K_MSEC(40));

	zassert_equal(sink_count, 1, "expected one delivered input");
	zassert_equal(sink_evs[0].src, child, "wrong src");
	zassert_equal(sink_evs[0].input_id, 0x0102, "wrong input_id");
	zassert_true(sink_evs[0].pressed, "expected press");

	/* Keep the key down, then go silent: heartbeat loss must depart the port
	 * and synthesize a release for the still-down key (rule 21). */
	k_sleep(K_MSEC(400));

	zassert_false(remappr_node_bus_port_ready(0),
		      "port should have departed");
	zassert_equal(sink_count, 2, "expected a synthesized release");
	zassert_equal(sink_evs[1].input_id, 0x0102, "released wrong key");
	zassert_false(sink_evs[1].pressed, "synthesized event must be a release");
}

/* Runtime role override (§29): a config blob flips the role over the compile-time
 * CONFIG_REMAPPR_NODE_BUS_MAIN pin without a rebuild. Pure accessor test — it
 * touches no bus state, so it does not perturb the lifecycle test above. */
ZTEST(node_bus_main, test_runtime_role_override)
{
	/* No blob loaded: the compile-time MAIN pin wins (coordinator). */
	zassert_true(remappr_node_bus_is_main(), "MAIN build defaults to coordinator");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_CLUSTER_MAIN, "main role bit");

	/* A blob demotes this node to follower at runtime. */
	zassert_ok(remappr_node_bus_set_main(false), "set_main(false)");
	zassert_false(remappr_node_bus_is_main(), "override -> follower");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_FOLLOWER, "follower role bit");
	zassert_false(remappr_node_bus_role() & REMAPPR_ROLE_CLUSTER_MAIN, "main bit cleared");

	/* And promotes it back, restoring the suite's default for any later test. */
	zassert_ok(remappr_node_bus_set_main(true), "set_main(true)");
	zassert_true(remappr_node_bus_is_main(), "override -> coordinator");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_CLUSTER_MAIN, "main role bit");
}

ZTEST_SUITE(node_bus_main, NULL, nb_setup, NULL, NULL, NULL);

#else /* child role */

/* Drain TX and return the first decoded INPUT_EVENT frame, if any. */
static bool tx_first_input(struct remappr_input_event *out)
{
	uint8_t raw[512];
	uint32_t n = uart_emul_get_tx_data(NB_UART, raw, sizeof(raw));
	size_t start = 0;

	for (size_t i = 0; i < n; i++) {
		if (raw[i] != REMAPPR_FRAME_DELIMITER) {
			continue;
		}
		if (i > start &&
		    remappr_input_event_deframe(&raw[start], i - start, out) ==
			    REMAPPR_NP_OK) {
			return true;
		}
		start = i + 1;
	}
	return false;
}

ZTEST(node_bus_node, test_child_join_and_upstream_forward)
{
	const uint16_t my_id = 3;

	/* Main's HELLO -> child negotiates and replies with its own HELLO. */
	inject_hello(0);
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO),
		     "child did not reply HELLO");

	/* Main assigns the short-id; the child then kicks off the §23 PTP
	 * exchange by sending a SYNC_REQ (4-byte TIME_SYNC). */
	uint8_t assign[4] = {(uint8_t)my_id, (uint8_t)(my_id >> 8), 1, 0};
	inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(40));

	uint8_t reqbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t reqlen = 0;
	zassert_true(tx_get_control(REMAPPR_PKT_TIME_SYNC, reqbuf, &reqlen),
		     "child did not send a SYNC_REQ");
	zassert_equal(reqlen, REMAPPR_SYNC_REQ_WIRE, "SYNC_REQ wrong length");

	struct remappr_sync_req req;
	zassert_equal(remappr_sync_req_decode(reqbuf, reqlen, &req),
		      REMAPPR_NP_OK, "SYNC_REQ decode");

	/* Answer with a SYNC_RESP echoing t1; the child folds the sample -> READY. */
	struct remappr_sync_resp resp = {
		.t1 = req.t1, .t2 = req.t1 + 50, .t3 = req.t1 + 60,
		.parent_root_offset = 0,
	};
	uint8_t respbuf[REMAPPR_SYNC_RESP_WIRE];
	int rn = remappr_sync_resp_encode(&resp, respbuf, sizeof(respbuf));

	zassert_equal(rn, REMAPPR_SYNC_RESP_WIRE, "SYNC_RESP encode");
	inject_control(REMAPPR_PKT_TIME_SYNC, 0, respbuf, (uint16_t)rn);
	k_sleep(K_MSEC(60));

	zassert_true(remappr_node_bus_port_ready(0),
		     "child did not reach READY after time-sync");

	/* Local input is framed and forwarded upstream, stamped with our id. */
	struct remappr_input_event local = {
		.kind = REMAPPR_INPUT_KEY,
		.pressed = true,
		.input_id = 0x0042,
	};
	zassert_ok(remappr_node_bus_submit_input(&local),
		   "submit_input failed");
	k_sleep(K_MSEC(40));

	struct remappr_input_event fwd;
	zassert_true(tx_first_input(&fwd), "no input forwarded upstream");
	zassert_equal(fwd.input_id, 0x0042, "wrong input_id forwarded");
	zassert_equal(fwd.src, my_id, "input not stamped with our short-id");
	zassert_true(fwd.pressed, "expected press");
}

/* Runtime role override (§29), follower build: default is follower, a blob can
 * promote it to coordinator at runtime. Pure accessor test — no bus state. */
ZTEST(node_bus_node, test_runtime_role_override)
{
	/* No blob loaded: a MAIN=n build is a follower. */
	zassert_false(remappr_node_bus_is_main(), "node build defaults to follower");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_FOLLOWER, "follower role bit");

	/* A blob promotes this node to coordinator at runtime. */
	zassert_ok(remappr_node_bus_set_main(true), "set_main(true)");
	zassert_true(remappr_node_bus_is_main(), "override -> coordinator");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_CLUSTER_MAIN, "main role bit");

	/* Restore the suite default. */
	zassert_ok(remappr_node_bus_set_main(false), "set_main(false)");
	zassert_false(remappr_node_bus_is_main(), "override -> follower");
}

ZTEST_SUITE(node_bus_node, NULL, nb_setup, NULL, NULL, NULL);

#endif /* CONFIG_REMAPPR_NODE_BUS_MAIN */
