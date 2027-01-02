/*
 * node_bus subsystem integration tests on uart_emul. The test process plays the
 * peer: it injects received frames with uart_emul_put_rx_data() and reads the
 * firmware's transmitted frames with uart_emul_get_tx_data(), exercising the
 * join handshake, input forwarding and heartbeat-loss departure (rule 21).
 *
 * Two scenarios (testcase.yaml): MAIN=y drives the main-side join FSM; MAIN=n
 * drives the child responder + upstream input forwarding.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <string.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/node_roster.h>
#include <remappr/node_election.h>
#include <remappr/node_timesync.h>
#include <remappr/config_sync.h>
#include <remappr/cluster.h>    /* §5.2 side resolution */
#include <remappr/cluster_ns.h> /* REMAPPR_CLUSTER_REFUSE_* */
#include <remappr/config_blob.h> /* REMAPPR_FWD_MODE_*, personality decoders */
#include <remappr/link_profile.h> /* N6 baud-switch: link profile + knob limits */
#include <remappr/power_svc.h>    /* §5.8 cluster power */

/* §5.2 side tail, last in a cluster image's HEARTBEAT. */
#define HB_SIDE_LEN (IS_ENABLED(CONFIG_REMAPPR_CLUSTER) ? REMAPPR_NODE_HB_SIDE_LEN : 0U)

/* §5.8: a peer HEARTBEAT with the 4-byte hash base, the status tail and the
 * power byte (the peer advertises ROLE_STATUS | POWER_LEVEL). */
__maybe_unused static void pw_heartbeat(uint16_t src, uint8_t power);

#define NB_UART DEVICE_DT_GET(DT_NODELABEL(nb_uart))

/* ---- captured input sink ------------------------------------------------- */

static struct remappr_input_event sink_evs[48];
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
__maybe_unused static bool tx_has_control(uint8_t type)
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

/* Drain TX and return the first decoded INPUT_EVENT frame, if any. */
__maybe_unused static bool tx_first_input(struct remappr_input_event *out)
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

/* Caps the injected peer HELLO advertises (0 for every suite but power). */
static uint32_t nb_hello_caps;

/* The side inject_hello() claims (0xFF: none, no side tail). */
__maybe_unused static uint8_t nb_hello_side = 0xFFU;

/* The columns of the one row of keys inject_hello() declares (0: no geometry). */
__maybe_unused static uint8_t nb_hello_keys;

/* The firmware major inject_hello() names in its cluster tail (0xFF: no tail). */
__maybe_unused static uint8_t nb_hello_major = 0xFFU;

__maybe_unused static void inject_hello(uint16_t src)
{
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		.caps = nb_hello_caps | ((nb_hello_side != 0xFFU) ? REMAPPR_NODE_CAP_SIDE : 0U) |
			((nb_hello_keys != 0U) ? REMAPPR_NODE_CAP_GEOMETRY : 0U) |
			((nb_hello_major != 0xFFU) ? REMAPPR_NODE_CAP_CLUSTER_ID : 0U),
		.port_count = 1,
		.max_baud = 1000000,
		.uid_len = 4,
		.uid = {0xDE, 0xAD, 0xBE, 0xEF},
		.has_side = nb_hello_side != 0xFFU,
		.side = nb_hello_side,
		.side_source = 2U,
		.has_geometry = nb_hello_keys != 0U,
		.rows = 1U,
		.cols = nb_hello_keys,
		.has_cluster = nb_hello_major != 0xFFU,
		.fw_major = nb_hello_major,
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
		.cluster_id = remappr_cluster_id_get(), /* ours: nothing to adopt */
#endif
	};
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_hello_encode(&hello, pl, sizeof(pl));

	zassert_true(n > 0, "hello encode failed (%d)", n);
	inject_control(REMAPPR_PKT_HELLO, src, pl, (uint16_t)n);
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A dispatch fixtures: the mode-A child's UID and the short-id the main
 * mints for it during the join (captured from the grant's NODE_INFO), so the
 * lifecycle test can assert remappr_node_bus_src_uid maps ev->src -> that UID. */
__maybe_unused static const uint8_t nb_pos_uid[5] = {0x11, 0x22, 0x33, 0x44, 0x55};
__maybe_unused static uint8_t nb_pos_granted;

/* §N4c self-describing join: the geometry that child declares about itself. */
#define NB_POS_ROWS 4U
#define NB_POS_COLS 6U
#define NB_POS_ENCODERS 1U
#define NB_POS_POINTERS 0U

/* Like inject_hello, but advertises the §N4c position capability and a chosen
 * UID, so a MAIN build learns this source's granted short-id -> UID at the join
 * grant (the mode-A coordinator dispatch). */
__maybe_unused static void inject_hello_pos(uint16_t src, const uint8_t *uid,
					    uint8_t uid_len)
{
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		.caps = REMAPPR_NODE_CAP_POSITION | REMAPPR_NODE_CAP_GEOMETRY,
		.port_count = 1,
		.max_baud = 1000000,
		.uid_len = uid_len,
		/* §N4c: the child also describes its own key space, so a coordinator
		 * can place it without a static map entry. */
		.has_geometry = true,
		.rows = NB_POS_ROWS, .cols = NB_POS_COLS,
		.encoder_count = NB_POS_ENCODERS, .pointer_count = NB_POS_POINTERS,
	};
	memcpy(hello.uid, uid, uid_len);

	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_hello_encode(&hello, pl, sizeof(pl));

	zassert_true(n > 0, "pos hello encode failed (%d)", n);
	inject_control(REMAPPR_PKT_HELLO, src, pl, (uint16_t)n);
}
#endif

/* ---- shared setup -------------------------------------------------------- */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) && \
	!IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE)
/* An image's own config store (§5.5): hands every pulled blob back later. */
static uint8_t src_got[256];
static int src_adopts;

static int src_active(const uint8_t **blob, size_t *len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return -ENOENT;
}

static int src_adopt(const uint8_t *blob, size_t len)
{
	memcpy(src_got, blob, MIN(len, sizeof(src_got)));
	src_adopts++;
	return -EINPROGRESS;
}

static const struct remappr_node_bus_config_src test_src = {
	.active = src_active,
	.adopt = src_adopt,
};
#endif

static void *nb_setup(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) && \
	!IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE)
	remappr_node_bus_set_config_src(&test_src);
#endif
	sink_count = 0;
	remappr_node_bus_set_input_sink(on_input, NULL);
	zassert_ok(remappr_node_bus_init(), "node_bus init failed");
	zassert_equal(remappr_node_bus_port_count(), 1, "expected 1 port");
	return NULL;
}

/* §8.2 direction: auto (D4 part 2): the cluster-port fixture with no fixed
 * direction (cport_auto.overlay). */
#define NB_TEST_AUTO DT_ENUM_HAS_VALUE(DT_NODELABEL(nb_cport0), direction, auto)

#if NB_TEST_AUTO
/* The image is a coordinator by Kconfig; remappr_node_bus_set_main() plays a
 * pushed config that changes the role. A port facing members mints short-ids
 * for a HELLO; a port facing the coordinator answers it and, once assigned,
 * starts time sync. */
static void auto_detect_edge(void)
{
	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(60));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain */
	remappr_node_bus_set_detect(0, true);
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS + 100));
}

ZTEST(node_bus_auto, test_auto_port_turns_with_the_role)
{
	auto_detect_edge();
	(void)tx_has_control(REMAPPR_PKT_NONE);
	inject_hello(7);
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_NODE_INFO),
		     "a coordinator's auto port must grant its member a short-id");

	/* A follower now: the link goes and the port faces the coordinator. */
	remappr_node_bus_set_main(false);
	k_sleep(K_MSEC(60));
	zassert_false(remappr_node_bus_port_ready(0), "the old link must go");
	(void)tx_has_control(REMAPPR_PKT_NONE);
	inject_hello(0);
	k_sleep(K_MSEC(60));
	zassert_false(tx_has_control(REMAPPR_PKT_NODE_INFO),
		      "a follower's port must not mint short-ids");
	uint8_t assign[4] = {9, 0, 1, 0};

	inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(40));
	zassert_true(tx_has_control(REMAPPR_PKT_TIME_SYNC),
		     "an assigned follower must start time sync");

	/* Coordinator again: the port faces members and grants ids once more. */
	remappr_node_bus_set_main(true);
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS + 100));
	(void)tx_has_control(REMAPPR_PKT_NONE);
	inject_hello(7);
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_NODE_INFO),
		     "back to coordinator, the port must grant short-ids again");

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ROSTER)
	/* The id granted before the turn went with the role: no ghost member. */
	struct remappr_roster r;

	zassert_ok(remappr_node_bus_roster_get(&r));
	zassert_equal(r.count, 2U, "itself and one member, not %u", r.count);
#endif
}

ZTEST_SUITE(node_bus_auto, NULL, nb_setup, NULL, NULL, NULL);

#elif defined(CONFIG_REMAPPR_NODE_BUS_ELECTION)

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

	/* D6 8d: a main flashed with the same image shares our node-id. Its
	 * beacons must still keep us following (not be taken for our own echo),
	 * so no fresh election starts after the miss limit (3 x 50 ms). */
	extern struct remappr_election_config nb_elect_cfg;

	zassert_not_equal(nb_elect_cfg.my_node_id, CONFIG_REMAPPR_NODE_BUS_NODE_ID,
			  "a cluster image must take its election id from the chip UID");
	(void)tx_has_control(REMAPPR_PKT_ELECTION_OFFER); /* drain */
	for (int i = 0; i < 8; i++) {
		inject_beacon(0xF000, CONFIG_REMAPPR_NODE_BUS_NODE_ID);
		k_sleep(K_MSEC(40));
	}
	zassert_false(tx_has_control(REMAPPR_PKT_ELECTION_OFFER),
		      "a same-node-id main's beacons did not keep the follower");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_FOLLOWER,
		     "node should still follow the same-node-id main");
}

/* N5b-5: remappr_node_bus_set_main seeds the election score from the config-blob
 * role — a coordinator campaigns at the USB top rank, a follower at NONE — and
 * returns 0 under election (it latches/seeds rather than the pre-N5b -ENOTSUP).
 * White-box on the FSM config, matching the elect_mac suite's extern idiom; the
 * seed field is set directly by set_main, so this is robust to FSM epoch state. */
ZTEST(node_bus_election, test_role_seeds_election_score)
{
	extern struct remappr_election_config nb_elect_cfg;

	/* Post-init live re-seed (the FSM is already up from nb_setup). */
	zassert_ok(remappr_node_bus_set_main(true), "set_main(true) under election");
	zassert_equal(nb_elect_cfg.self.transport_class, REMAPPR_XPORT_USB,
		      "coordinator role must seed the USB transport class");

	zassert_ok(remappr_node_bus_set_main(false), "set_main(false) under election");
	zassert_equal(nb_elect_cfg.self.transport_class, REMAPPR_XPORT_NONE,
		      "follower role must seed the NONE transport class");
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

	/* A child built without config-sync heartbeats the bare 4-byte hash: the
	 * join still completes (it used to sit in CONFIG_CHECK for good). */
	const uint8_t legacy_hb[4] = {0x11, 0x22, 0x33, 0x44};

	inject_control(REMAPPR_PKT_HEARTBEAT, 7, legacy_hb, sizeof(legacy_hb));
	k_sleep(K_MSEC(40));
	zassert_true(remappr_node_bus_port_ready(0), "a child without config-sync never joined");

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

/* A parent that replicates no config, such as a mouse: its heartbeat has the 4-byte
 * base alone, which names no config. The child joins, types and pulls nothing. */
ZTEST(node_bus_config_sync, test_a_parent_without_configs)
{
	static const uint8_t base[4] = {1, 2, 3, 4};
	const struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_KEY, .pressed = true, .input_id = 0x04,
	};
	struct remappr_input_event sent;

	cfg_drive_child_ready(3);
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain */
	for (int i = 0; i < 4; i++) {
		inject_control(REMAPPR_PKT_HEARTBEAT, 0, base, sizeof(base));
		k_sleep(K_MSEC(40));
	}
	zassert_false(tx_has_control(REMAPPR_PKT_CONFIG_SYNC), "pulled from a parent with none");
	zassert_true(remappr_node_bus_port_ready(0), "the child left");

	zassert_ok(remappr_node_bus_submit_input(&ev));
	k_sleep(K_MSEC(40));
	zassert_true(tx_first_input(&sent), "the key did not go out");
	zassert_equal(sent.input_id, 0x04);
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE)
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

/* §19 pull robustness (runs after the pull above — alphabetical): a pull that
 * stalls (lost REQ/CHUNK) is re-requested on the next parent heartbeat, and a
 * blob that cannot be adopted is not pulled again until the parent advertises a
 * different identity — no full-blob re-pull every heartbeat. */
ZTEST(node_bus_config_sync, test_child_retries_stall_and_skips_failed_blob)
{
	struct bb blob;
	struct remappr_blob_header hdr;
	uint8_t reqbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t reqlen = 0;

	cfg_drive_child_ready(3);
	cfg_build_blob(&blob, 3);
	zassert_equal(remappr_blob_validate(blob.buf, blob.len, &hdr),
		      REMAPPR_CONFIG_OK, "built test blob is invalid");

	/* Parent advertises v3 -> pull starts. */
	(void)tx_has_control(REMAPPR_PKT_NONE);
	cfg_send_heartbeat(0, hdr.config_version, hdr.crc32);
	k_sleep(K_MSEC(40));
	zassert_true(tx_get_control(REMAPPR_PKT_CONFIG_SYNC, reqbuf, &reqlen),
		     "child did not start the pull");

	/* The REQ is "lost" (never answered): the next heartbeat re-requests. */
	cfg_send_heartbeat(0, hdr.config_version, hdr.crc32);
	k_sleep(K_MSEC(40));
	zassert_true(tx_get_control(REMAPPR_PKT_CONFIG_SYNC, reqbuf, &reqlen),
		     "a stalled pull must be re-requested");

	/* Serve a corrupted copy (its body no longer matches the header crc): the
	 * child assembles it, the store rejects it, the child keeps v2. */
	blob.buf[blob.len - 1] ^= 0xFFU;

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
	zassert_equal(remappr_node_bus_config_version(), 2,
		      "a blob that fails validation must not be adopted");

	/* Same identity again: latched as failed, so no new pull. */
	(void)tx_has_control(REMAPPR_PKT_NONE);
	cfg_send_heartbeat(0, hdr.config_version, hdr.crc32);
	k_sleep(K_MSEC(40));
	zassert_false(tx_has_control(REMAPPR_PKT_CONFIG_SYNC),
		      "a failed blob must not be re-pulled every heartbeat");

	/* A different identity from the parent is pulled as usual. */
	cfg_send_heartbeat(0, hdr.config_version + 1U, hdr.crc32 ^ 0x5A5A5A5AU);
	k_sleep(K_MSEC(40));
	zassert_true(tx_has_control(REMAPPR_PKT_CONFIG_SYNC),
		     "a new parent identity must start a pull");
}

#else /* an image's own config source (§5.5): async adopt, refusal latch */

/* Advertise @p hdr, answer the REQ with the whole @p blob in one CHUNK. */
static void cfg_serve(const struct bb *blob, const struct remappr_blob_header *hdr)
{
	uint8_t reqbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t reqlen = 0;

	(void)tx_has_control(REMAPPR_PKT_NONE);
	cfg_send_heartbeat(0, hdr->config_version, hdr->crc32);
	k_sleep(K_MSEC(40));
	zassert_true(tx_get_control(REMAPPR_PKT_CONFIG_SYNC, reqbuf, &reqlen),
		     "child did not start the pull");

	struct remappr_cfgsync_chunk chunk = {
		.version = hdr->config_version,
		.total_len = blob->len,
		.blob_crc = hdr->crc32,
		.len = (uint16_t)blob->len,
		.data = blob->buf,
	};
	uint8_t cbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	int cn = remappr_cfgsync_chunk_encode(&chunk, cbuf, sizeof(cbuf));

	zassert_true(cn > 0, "chunk encode failed (%d)", cn);
	inject_control(REMAPPR_PKT_CONFIG_SYNC, 0, cbuf, (uint16_t)cn);
	k_sleep(K_MSEC(60));
}

ZTEST(node_bus_config_sync, test_source_adopts_later_and_refusal_latches)
{
	struct bb blob;
	struct remappr_blob_header hdr;

	cfg_drive_child_ready(3);
	cfg_build_blob(&blob, 2);
	zassert_equal(remappr_blob_validate(blob.buf, blob.len, &hdr), REMAPPR_CONFIG_OK);

	cfg_serve(&blob, &hdr);
	zassert_equal(src_adopts, 1, "the pulled blob goes to the source");
	zassert_mem_equal(src_got, blob.buf, blob.len, "the source gets the whole blob");
	zassert_equal(remappr_node_bus_config_src_positions(), 0, "a parent that declared no keys");
	zassert_equal(remappr_node_bus_config_version(), 0, "adopted only when it says so");

	/* While the source adopts, the same identity starts no second pull. */
	(void)tx_has_control(REMAPPR_PKT_NONE);
	cfg_send_heartbeat(0, hdr.config_version, hdr.crc32);
	k_sleep(K_MSEC(40));
	zassert_false(tx_has_control(REMAPPR_PKT_CONFIG_SYNC), "pulled again mid-adopt");

	/* The source refuses it: latched, never pulled again. */
	remappr_node_bus_config_adopted(-REMAPPR_CLUSTER_REFUSE_TABLE);
	k_sleep(K_MSEC(40));
	cfg_send_heartbeat(0, hdr.config_version, hdr.crc32);
	k_sleep(K_MSEC(40));
	zassert_false(tx_has_control(REMAPPR_PKT_CONFIG_SYNC), "a refused blob was re-pulled");

	/* The parent re-HELLOs after its COMMIT (the link stays up, we stay
	 * joined): its next identity must still be pulled. */
	nb_hello_keys = 40U;
	inject_hello(0);
	nb_hello_keys = 0U;
	k_sleep(K_MSEC(40));

	/* A newer one is adopted; the identity comes from the source's commit. */
	cfg_build_blob(&blob, 3);
	zassert_equal(remappr_blob_validate(blob.buf, blob.len, &hdr), REMAPPR_CONFIG_OK);
	cfg_serve(&blob, &hdr);
	zassert_equal(src_adopts, 2);
	zassert_equal(remappr_node_bus_config_src_positions(), 40, "the keys its HELLO declared");
	remappr_node_bus_config_changed(hdr.config_version, hdr.crc32);
	remappr_node_bus_config_adopted(0);
	k_sleep(K_MSEC(40));
	zassert_equal(remappr_node_bus_config_version(), 3);
	zassert_equal(remappr_node_bus_config_crc(), hdr.crc32);
}
#endif /* CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE */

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

static void inject_input_kind(uint8_t kind, uint16_t src, uint16_t input_id, bool pressed)
{
	struct remappr_input_event ev = {
		.kind = kind,
		.pressed = pressed,
		.src = (uint8_t)src,
		.input_id = input_id,
	};
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
	int n = remappr_input_event_frame(&ev, frame, sizeof(frame));

	zassert_true(n > 0, "input frame build failed (%d)", n);
	uart_emul_put_rx_data(NB_UART, frame, (size_t)n);
}

static void inject_input(uint16_t src, uint16_t input_id, bool pressed)
{
	inject_input_kind(REMAPPR_INPUT_KEY, src, input_id, pressed);
}

/* Walk the main from detect through HELLO/assign/time-sync/config-check to
 * READY by playing the child's half of the handshake. */
static void drive_main_to_ready(uint16_t child)
{
	/* Force a fresh DETECT edge so the HELLO fires here regardless of a prior
	 * test in this shared-singleton suite having consumed the boot HELLO (the
	 * detect was auto-asserted once at init; the main emits HELLO on the edge,
	 * not periodically). */
	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(60));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* flush any stale TX */
	remappr_node_bus_set_detect(0, true);

	/* Detect debounce -> HELLO. */
	k_sleep(K_MSEC(120));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO),
		     "main did not send HELLO after detect");

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: the child advertises CAP_POSITION, so the main caches its
	 * short-id -> UID at the grant. Capture the minted id from the NODE_INFO —
	 * it is what the child would stamp as ev->src, the RX resolve key. */
	inject_hello_pos(child, nb_pos_uid, sizeof(nb_pos_uid));
	k_sleep(K_MSEC(60));
	{
		uint8_t ni[REMAPPR_CTRL_MAX_PAYLOAD];
		uint16_t ni_len = 0;

		zassert_true(tx_get_control(REMAPPR_PKT_NODE_INFO, ni, &ni_len),
			     "main did not assign a short-id");
		zassert_true(ni_len >= 2, "NODE_INFO payload too short");
		nb_pos_granted = ni[0];
	}
#else
	inject_hello(child);
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_NODE_INFO),
		     "main did not assign a short-id");
#endif

	/* Child echoes TIME_SYNC -> sync complete; then heartbeats its config
	 * hash -> config check passes -> READY. */
	inject_control(REMAPPR_PKT_TIME_SYNC, child, (uint8_t[]){0, 0, 0, 0}, 4);
	k_sleep(K_MSEC(40));
	if (nb_hello_caps & REMAPPR_NODE_CAP_POWER_LEVEL) {
		pw_heartbeat(child, 0U);
	} else {
		inject_heartbeat(child, 0);
	}
	k_sleep(K_MSEC(40));

	zassert_true(remappr_node_bus_port_ready(0),
		     "main port did not reach READY");
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
/* §5.2 loss-repair reconcile suite. Runs *instead of* node_bus_main in this
 * config so the persistent node_bus thread still sees one deterministic join
 * lifecycle (a second join-driving suite would race it). */

/* Inject a child's held-key STATE_SNAPSHOT: u8 count, then count×{src,id_lo,id_hi}. */
static void inject_snapshot(uint16_t src, const uint8_t *entries, uint8_t count)
{
	uint8_t pl[1 + 16 * 3]; /* up to NB_PRESSED_MAX (subsys-private) entries */

	zassert_true(count <= 16, "snapshot too large for test buffer");
	pl[0] = count;
	if (count) {
		memcpy(&pl[1], entries, (size_t)count * 3);
	}
	inject_control(REMAPPR_PKT_STATE_SNAPSHOT, src, pl,
		       (uint16_t)(1 + (int)count * 3));
}

ZTEST(node_bus_refresh, test_snapshot_reconciles_lost_press_and_release)
{
	const uint16_t child = 7;

	drive_main_to_ready(child);

	/* Press A and B: both consumed, delivered, tracked in pressed[]. */
	sink_count = 0;
	inject_input(child, 0x0041, true);
	inject_input(child, 0x0042, true);
	k_sleep(K_MSEC(40));
	zassert_equal(sink_count, 2, "two presses delivered");

	/* The child's snapshot lists {A, C}: B's release was lost (stuck) and C's
	 * press was lost (missing). Reconcile must release B and press C, leave A. */
	sink_count = 0;
	static const uint8_t snap[] = {
		7, 0x41, 0x00, /* A still held */
		7, 0x43, 0x00, /* C newly held (lost press) */
	};
	inject_snapshot(child, snap, 2);
	k_sleep(K_MSEC(40));

	bool rel_b = false, press_c = false;

	for (uint8_t i = 0; i < sink_count; i++) {
		zassert_not_equal(sink_evs[i].input_id, 0x0041,
				  "key A must not be disturbed");
		if (sink_evs[i].input_id == 0x0042 && !sink_evs[i].pressed) {
			rel_b = true;
		}
		if (sink_evs[i].input_id == 0x0043 && sink_evs[i].pressed) {
			press_c = true;
		}
	}
	zassert_true(rel_b, "stuck key B not released");
	zassert_true(press_c, "missing key C not pressed");
	zassert_equal(sink_count, 2, "only B release + C press expected");

	/* An empty snapshot then releases everything still held (A and C). */
	sink_count = 0;
	inject_snapshot(child, NULL, 0);
	k_sleep(K_MSEC(40));
	zassert_equal(sink_count, 2, "empty snapshot releases both held keys");
	for (uint8_t i = 0; i < sink_count; i++) {
		zassert_false(sink_evs[i].pressed,
			      "empty snapshot must yield releases only");
	}
}

ZTEST_SUITE(node_bus_refresh, NULL, nb_setup, NULL, NULL, NULL);

#else /* !CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH */
/* One linear lifecycle: join -> forward input -> heartbeat-loss departure with
 * synthesized release. Single test so the persistent node_bus thread + FSM see
 * a deterministic sequence (the join handshake only happens once). */
ZTEST(node_bus_main, test_join_forward_and_departure)
{
	const uint16_t child = 7;

	drive_main_to_ready(child);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A coordinator dispatch: the join above cached the child's
	 * (granted short-id -> UID); the RX resolve path reads it via
	 * remappr_node_bus_src_uid. An unknown src (a relayed descendant, a mode-B
	 * node, a bad id) and the 0 sentinel resolve to nothing — the NO_NODE drop. */
	{
		uint8_t out[REMAPPR_CLUSTER_UID_MAX];
		uint8_t out_len = 0;

		zassert_not_equal(nb_pos_granted, 0, "a granted short-id is never 0");
		zassert_true(remappr_node_bus_src_uid(nb_pos_granted, out, &out_len),
			     "granted mode-A src must resolve to its UID");
		zassert_equal(out_len, sizeof(nb_pos_uid), "wrong UID length");
		zassert_mem_equal(out, nb_pos_uid, sizeof(nb_pos_uid), "wrong UID bytes");

		/* uid_len_out alone (uid_out == NULL) is a valid presence probe. */
		uint8_t len_only = 0;

		zassert_true(remappr_node_bus_src_uid(nb_pos_granted, NULL, &len_only),
			     "presence probe must succeed");
		zassert_equal(len_only, sizeof(nb_pos_uid), "probe wrong length");

		zassert_false(remappr_node_bus_src_uid((uint8_t)(nb_pos_granted + 100),
						       out, &out_len),
			      "unknown src must not resolve");
		zassert_false(remappr_node_bus_src_uid(0, out, &out_len),
			      "src 0 is the empty-slot sentinel");

		/* §N4c self-describing join: the same grant cached what the child
		 * declared about its own key space, so the coordinator can size the
		 * position range it hands it. */
		uint8_t rows = 0, cols = 0;
		uint16_t enc = 0xFFFF, ptr = 0xFFFF;

		zassert_true(remappr_node_bus_src_geometry(nb_pos_granted, &rows, &cols,
							   &enc, &ptr),
			     "granted mode-A src declared geometry");
		zassert_equal(rows, NB_POS_ROWS, "rows");
		zassert_equal(cols, NB_POS_COLS, "cols");
		zassert_equal(enc, NB_POS_ENCODERS, "encoders");
		zassert_equal(ptr, NB_POS_POINTERS, "pointers");

		/* NULL outs are a valid presence probe; an unknown src declares nothing. */
		zassert_true(remappr_node_bus_src_geometry(nb_pos_granted, NULL, NULL,
							   NULL, NULL),
			     "presence probe must succeed");
		zassert_false(remappr_node_bus_src_geometry(
				      (uint8_t)(nb_pos_granted + 100), &rows, &cols,
				      &enc, &ptr),
			      "unknown src declares no geometry");
		zassert_false(remappr_node_bus_src_geometry(0, NULL, NULL, NULL, NULL),
			      "src 0 is the empty-slot sentinel");
	}
#endif

	/* A READY child's extra HELLO (a re-HELLO after a caps change, a reply to a
	 * HELLO of ours) only refreshes its caps: no second short-id is minted, no
	 * second NODE_INFO goes out, and no stale mode-A identity is learned. */
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	inject_hello_pos(child, nb_pos_uid, sizeof(nb_pos_uid));
#else
	inject_hello(child);
#endif
	k_sleep(K_MSEC(40));
	zassert_false(tx_has_control(REMAPPR_PKT_NODE_INFO),
		      "a duplicate HELLO must not mint another short-id");
	zassert_true(remappr_node_bus_port_ready(0), "join undisturbed");
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	zassert_true(remappr_node_bus_src_uid(nb_pos_granted, NULL, NULL),
		     "the granted src still resolves");
	zassert_false(remappr_node_bus_src_uid((uint8_t)(nb_pos_granted + 1), NULL, NULL),
		      "no identity learned under a burned id");
#endif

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
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* The departure handed the child's short-id back: its mode-A identity is
	 * forgotten (after the release above, which still had to resolve). */
	zassert_false(remappr_node_bus_src_uid(nb_pos_granted, NULL, NULL),
		      "a departed child's identity must be forgotten");
#endif

	/* The child stays away (powered off, held in reset while flashing). The
	 * departure re-arms the join once; its HELLO and the crossover retry go
	 * unanswered and the join is abandoned. DETECT never drops on a port with
	 * no DETECT line, so no re-plug edge will come: the port must re-probe on
	 * its own, or the child could never rejoin. */
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS +
		       2 * CONFIG_REMAPPR_NODE_BUS_HELLO_TIMEOUT_MS + 180));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain the abandoned attempt */
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HELLO_TIMEOUT_MS + 300));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO),
		     "an abandoned port with DETECT asserted must re-probe");

	/* The child is back and answers the probe: it rejoins without a re-plug. */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	inject_hello_pos(child, nb_pos_uid, sizeof(nb_pos_uid));
#else
	inject_hello(child);
#endif
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_NODE_INFO),
		     "the returning child must be granted a short-id");

	/* ...and is lost again mid-join (reset before its SYNC_REQ). The join is
	 * in TIME_SYNC: the silence must depart the
	 * port so it re-probes, or the child could never rejoin. */
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS +
		       CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS + 150));
	zassert_false(remappr_node_bus_port_ready(0), "never reached READY");
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO),
		     "a port that lost its child mid-join must re-probe");
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	inject_hello_pos(child, nb_pos_uid, sizeof(nb_pos_uid));
#else
	inject_hello(child);
#endif
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_NODE_INFO),
		     "the child must be granted a short-id again");

	/* Park the port the way the next drive_main_to_ready() expects. */
	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(60));
	remappr_node_bus_set_detect(0, true);
}

/* Consumer and system-control records are full-state: the usage while held, 0 on
 * release. A departure must therefore send 0, once per kind, even after the held
 * usage changed. An encoder detent holds nothing (`pressed` is its direction), and
 * a slider move sharing a key's input_id must not untrack that key. */
ZTEST(node_bus_main, test_departure_clears_held_usages)
{
	const uint16_t child = 7;

	drive_main_to_ready(child);
	sink_count = 0;
	inject_input_kind(REMAPPR_INPUT_CONSUMER, child, 0x00E9, true);
	inject_input_kind(REMAPPR_INPUT_CONSUMER, child, 0x00EA, true);
	inject_input_kind(REMAPPR_INPUT_SYSCTRL, child, 0x0082, true);
	inject_input_kind(REMAPPR_INPUT_ENCODER, child, 0, true);
	inject_input(child, 0x0005, true);
	inject_input_kind(REMAPPR_INPUT_SLIDER, child, 0x0005, false);
	k_sleep(K_MSEC(40));
	zassert_equal(sink_count, 6, "every live event is delivered");

	sink_count = 0;
	k_sleep(K_MSEC(400));
	zassert_false(remappr_node_bus_port_ready(0), "port should have departed");
	zassert_equal(sink_count, 3, "one release per held kind, got %u", sink_count);
	zassert_equal(sink_evs[0].kind, REMAPPR_INPUT_CONSUMER, "consumer first");
	zassert_equal(sink_evs[0].input_id, 0, "consumer must clear to 0");
	zassert_false(sink_evs[0].pressed, "consumer release");
	zassert_equal(sink_evs[1].kind, REMAPPR_INPUT_SYSCTRL, "sysctrl second");
	zassert_equal(sink_evs[1].input_id, 0, "sysctrl must clear to 0");
	zassert_false(sink_evs[1].pressed, "sysctrl release");
	zassert_equal(sink_evs[2].kind, REMAPPR_INPUT_KEY, "key last");
	zassert_equal(sink_evs[2].input_id, 0x0005, "a key releases its own id");
	zassert_false(sink_evs[2].pressed, "key release");

	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(60));
	remappr_node_bus_set_detect(0, true);
}

/* MOTION, SCROLL and AXIS (device model §9.2) hold nothing: a departure releases
 * only the key, even if a member sets `pressed` on them or one shares the key's
 * input_id. */
ZTEST(node_bus_main, test_departure_skips_motion_kinds)
{
	const uint16_t child = 7;

	drive_main_to_ready(child);
	sink_count = 0;
	inject_input_kind(REMAPPR_INPUT_MOTION, child, 0x0005, true);
	inject_input_kind(REMAPPR_INPUT_SCROLL, child, 0x0102, true);
	inject_input_kind(REMAPPR_INPUT_AXIS, child, 0x7FFF, true);
	inject_input(child, 0x0005, true);
	inject_input_kind(REMAPPR_INPUT_MOTION, child, 0x0005, false);
	k_sleep(K_MSEC(40));
	zassert_equal(sink_count, 5, "every live event is delivered");

	sink_count = 0;
	k_sleep(K_MSEC(400));
	zassert_false(remappr_node_bus_port_ready(0), "port should have departed");
	zassert_equal(sink_count, 1, "only the key is released, got %u", sink_count);
	zassert_equal(sink_evs[0].kind, REMAPPR_INPUT_KEY, "key release");
	zassert_equal(sink_evs[0].input_id, 0x0005, "a key releases its own id");
	zassert_false(sink_evs[0].pressed, "key release");

	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(60));
	remappr_node_bus_set_detect(0, true);
}

/* A normal full-state release frees its slot: more press/release cycles than the
 * tracker has slots (NB_PRESSED_MAX, subsys-private) must leave room for a key. */
ZTEST(node_bus_main, test_usage_release_frees_its_slot)
{
	const uint16_t child = 7;

	drive_main_to_ready(child);
	sink_count = 0;
	for (uint16_t i = 0; i < 16U; i++) {
		inject_input_kind(REMAPPR_INPUT_CONSUMER, child, 0x0100 + i, true);
		inject_input_kind(REMAPPR_INPUT_CONSUMER, child, 0, false);
		if ((i & 3U) != 3U) {
			continue;
		}
		k_sleep(K_MSEC(20)); /* drain a batch before the RX FIFO fills */
		zassert_equal(sink_count, 8, "batch delivered, got %u", sink_count);
		sink_count = 0;
	}

	inject_input(child, 0x0005, true);
	k_sleep(K_MSEC(40));
	zassert_equal(sink_count, 1, "key press delivered");

	k_sleep(K_MSEC(400));
	zassert_false(remappr_node_bus_port_ready(0), "port should have departed");
	zassert_equal(sink_count, 2, "the key must still be tracked, got %u", sink_count);
	zassert_equal(sink_evs[1].kind, REMAPPR_INPUT_KEY, "key release");
	zassert_equal(sink_evs[1].input_id, 0x0005, "released wrong key");
	zassert_false(sink_evs[1].pressed, "synthesized event must be a release");

	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(60));
	remappr_node_bus_set_detect(0, true);
}

/* A member that leaves holding more keys than the tracker has slots
 * (NB_PRESSED_MAX, subsys-private) must not leave one stuck: every press that
 * was delivered gets its release. */
ZTEST(node_bus_main, test_departure_releases_more_keys_than_tracked)
{
	const uint16_t child = 7;
	const uint16_t first = 0x0010;
	int down[20] = {0};
	int pressed = 0;

	drive_main_to_ready(child);
	sink_count = 0;
	for (uint16_t i = 0; i < ARRAY_SIZE(down); i++) {
		inject_input(child, first + i, true);
		if ((i & 3U) == 3U) {
			k_sleep(K_MSEC(20)); /* drain a batch before the RX FIFO fills */
		}
	}
	k_sleep(K_MSEC(400));
	zassert_false(remappr_node_bus_port_ready(0), "port should have departed");

	for (uint8_t i = 0; i < sink_count; i++) {
		const uint16_t key = sink_evs[i].input_id - first;

		zassert_true(key < ARRAY_SIZE(down), "unexpected key 0x%04x",
			     sink_evs[i].input_id);
		down[key] += sink_evs[i].pressed ? 1 : -1;
		pressed += sink_evs[i].pressed ? 1 : 0;
	}
	zassert_true(pressed >= 16, "only %d presses delivered", pressed);
	for (size_t i = 0; i < ARRAY_SIZE(down); i++) {
		zassert_equal(down[i], 0, "key %u left stuck", (unsigned int)i);
	}

	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(60));
	remappr_node_bus_set_detect(0, true);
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

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §6 (N5b) promote->mode-B: a mode-A MAIN re-advertises via nb_rehello_all and
 * carries CAP_POSITION only while it holds a resolvable cluster map. */
void nb_rehello_all(void);

static bool main_hello_advertises_position(void)
{
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;
	struct remappr_hello adv;

	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain prior TX */
	nb_rehello_all();
	k_sleep(K_MSEC(40));
	zassert_true(tx_get_control(REMAPPR_PKT_HELLO, pl, &len), "no HELLO emitted");
	zassert_equal(remappr_hello_decode(pl, len, &adv), REMAPPR_NP_OK,
		      "HELLO decode");
	return (adv.caps & REMAPPR_NODE_CAP_POSITION) != 0U;
}

ZTEST(node_bus_main, test_promote_demotes_to_mode_b)
{
	zassert_ok(remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_PHYSICAL),
		   "select mode-A");

	/* A mode-A main WITHOUT a resolvable cluster map (e.g. a follower just
	 * promoted by election) must retract CAP_POSITION so its followers stay
	 * mode B instead of forwarding raw positions it cannot place. */
	zassert_ok(remappr_node_bus_set_cluster_resolvable(false), "no map");
	zassert_false(main_hello_advertises_position(),
		      "a mode-A main with no cluster map must retract CAP_POSITION");

	/* A mode-A main WITH a resolvable map (a designated coordinator) advertises
	 * mode A as usual. */
	zassert_ok(remappr_node_bus_set_cluster_resolvable(true), "map present");
	zassert_true(main_hello_advertises_position(),
		     "a mode-A main with a cluster map advertises CAP_POSITION");
}

/* §N4c self-describing join: what this node declares about itself rides its own
 * HELLO, gated on the declaration — an undeclared (headless / buttons-only) node
 * emits the HELLO it always did. */
ZTEST(node_bus_main, test_own_geometry_rides_hello)
{
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;
	struct remappr_hello adv;

	zassert_ok(remappr_node_bus_set_geometry(3, 5, 2, 1), "declare geometry");
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain prior TX */
	nb_rehello_all();
	k_sleep(K_MSEC(40));
	zassert_true(tx_get_control(REMAPPR_PKT_HELLO, pl, &len), "no HELLO emitted");
	zassert_equal(remappr_hello_decode(pl, len, &adv), REMAPPR_NP_OK, "decode");
	zassert_true(adv.caps & REMAPPR_NODE_CAP_GEOMETRY, "cap must be advertised");
	zassert_true(adv.has_geometry, "tail must be present");
	zassert_equal(adv.rows, 3, "rows");
	zassert_equal(adv.cols, 5, "cols");
	zassert_equal(adv.encoder_count, 2, "encoders");
	zassert_equal(adv.pointer_count, 1, "pointers");

	/* A zero key space declares nothing: no cap bit, no tail. Also restores the
	 * suite default (the fixtures above never set geometry on this node). */
	zassert_ok(remappr_node_bus_set_geometry(0, 0, 0, 0), "undeclare");
	(void)tx_has_control(REMAPPR_PKT_NONE);
	nb_rehello_all();
	k_sleep(K_MSEC(40));
	zassert_true(tx_get_control(REMAPPR_PKT_HELLO, pl, &len), "no HELLO emitted");
	zassert_equal(remappr_hello_decode(pl, len, &adv), REMAPPR_NP_OK, "decode");
	zassert_false(adv.caps & REMAPPR_NODE_CAP_GEOMETRY, "cap must be cleared");
	zassert_false(adv.has_geometry, "tail must not ride");
}

ZTEST(node_bus_main, test_retract_position_drops_cluster_to_mode_b)
{
	/* Self-contained preconditions (suite runs alphabetically): a mode-A
	 * coordinator that holds a resolvable map advertises CAP_POSITION. */
	zassert_ok(remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_PHYSICAL),
		   "select mode-A");
	zassert_ok(remappr_node_bus_set_cluster_resolvable(true), "map present");
	zassert_true(main_hello_advertises_position(),
		     "a mode-A coordinator with a map advertises CAP_POSITION");

	/* An unplaceable (unmapped / hot-plugged) follower — a NO_NODE resolve on
	 * the app RX path — retracts mode A at runtime, so every follower falls back
	 * to self-resolved HID (mode B) rather than forwarding positions this node
	 * cannot place. */
	zassert_ok(remappr_node_bus_retract_position(), "retract");
	zassert_false(main_hello_advertises_position(),
		      "after retract, the coordinator must not advertise CAP_POSITION");

	/* Idempotent while already mode B. */
	zassert_ok(remappr_node_bus_retract_position(), "retract is idempotent");
	zassert_false(main_hello_advertises_position(), "still mode B");

	/* Restore for any later test that assumes a resolvable coordinator. */
	zassert_ok(remappr_node_bus_set_cluster_resolvable(true), "restore");
}
#endif /* CONFIG_REMAPPR_NODE_BUS_POSITION_FWD */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
/* ---- §8 (N6) runtime baud switch ----------------------------------------- *
 * uart_emul stores the configured rate but does not model the physical baud, so
 * these cover the wire handshake, the capability gating and the initiator
 * trigger. The live uart_configure() sequencing + silent-link revert are
 * validated on hardware (two nodes). */

static uint32_t rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Inject a peer HELLO advertising a chosen capability set. */
static void inject_hello_caps(uint16_t src, uint32_t caps)
{
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		.caps = caps,
		.port_count = 1,
		.max_baud = 2000000,
		.uid_len = 4,
		.uid = {0xDE, 0xAD, 0xBE, 0xEF},
	};
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_hello_encode(&hello, pl, sizeof(pl));

	zassert_true(n > 0, "hello encode failed (%d)", n);
	inject_control(REMAPPR_PKT_HELLO, src, pl, (uint16_t)n);
}

/* Our own HELLO advertises the capability and the negotiable ceiling. */
ZTEST(node_bus_main, test_baud_switch_hello_advertises_cap)
{
	uint8_t hb[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t hl = 0;
	struct remappr_hello h;

	/* Bounce DETECT so a fresh HELLO is emitted regardless of prior drains. */
	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(80));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* flush TX */
	remappr_node_bus_set_detect(0, true);
	k_sleep(K_MSEC(160));

	zassert_true(tx_get_control(REMAPPR_PKT_HELLO, hb, &hl), "no HELLO emitted");
	zassert_equal(remappr_hello_decode(hb, hl, &h), REMAPPR_NP_OK, "HELLO decode");
	zassert_true(h.caps & REMAPPR_NODE_CAP_BAUD_SWITCH,
		     "HELLO must advertise CAP_BAUD_SWITCH");
	zassert_equal(h.max_baud, 2000000U,
		      "HELLO advertises the firmware USART_BAUD knob ceiling");
}

/* A capable peer's REQ is answered with an ACK echoing the clamped baud. */
ZTEST(node_bus_main, test_baud_switch_req_acked)
{
	uint8_t req[4], ack[16];
	uint16_t acklen = 0;

	inject_hello_caps(7, REMAPPR_NODE_CAP_BAUD_SWITCH);
	k_sleep(K_MSEC(40));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain the join grant + HELLO */

	req[0] = 0x80; req[1] = 0x84; req[2] = 0x1E; req[3] = 0x00; /* 2000000 LE */
	inject_control(REMAPPR_PKT_BAUD_SWITCH_REQ, 7, req, sizeof(req));
	k_sleep(K_MSEC(40));

	zassert_true(tx_get_control(REMAPPR_PKT_BAUD_SWITCH_ACK, ack, &acklen),
		     "no ACK to a capable peer's REQ");
	zassert_equal(acklen, 4, "ACK carries the u32 baud");
	zassert_equal(rd_le32(ack), 2000000U, "ACK echoes the clamped baud");
}

/* A REQ from a peer that never advertised the capability is ignored. */
ZTEST(node_bus_main, test_baud_switch_req_gated_without_cap)
{
	uint8_t req[4] = { 0x80, 0x84, 0x1E, 0x00 };

	inject_hello_caps(8, 0U); /* peer without CAP_BAUD_SWITCH */
	k_sleep(K_MSEC(40));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* flush TX */

	inject_control(REMAPPR_PKT_BAUD_SWITCH_REQ, 8, req, sizeof(req));
	k_sleep(K_MSEC(40));

	zassert_false(tx_has_control(REMAPPR_PKT_BAUD_SWITCH_ACK),
		      "must not ACK a peer that never advertised the capability");
}

/* A resolved link profile with a non-default baud makes the node initiate a REQ
 * to a capable peer. */
ZTEST(node_bus_main, test_baud_switch_initiates_on_profile)
{
	struct remappr_link_profile prof;
	uint8_t reqbuf[16];
	uint16_t reqlen = 0;

	remappr_link_profile_default(&prof);
	prof.usart_baud = 1500000U; /* in-range, != the DT current-speed (0) */
	zassert_ok(remappr_node_bus_apply_link_profile(&prof), "apply link profile");

	inject_hello_caps(9, REMAPPR_NODE_CAP_BAUD_SWITCH);
	(void)tx_has_control(REMAPPR_PKT_NONE); /* flush prior TX */
	k_sleep(K_MSEC(80)); /* join + a service tick fires the REQ */

	zassert_true(tx_get_control(REMAPPR_PKT_BAUD_SWITCH_REQ, reqbuf, &reqlen),
		     "node did not initiate a REQ for the profile baud");
	zassert_equal(reqlen, 4, "REQ carries the u32 baud");
	zassert_equal(rd_le32(reqbuf), 1500000U, "REQ proposes the profile baud");
}

/* A COMMIT re-applies the link profile from the main loop: the same baud again
 * must not restart a handshake in flight (it would drop a pending switch's
 * revert); the node_bus thread applies it, and only a new baud re-arms. */
ZTEST(node_bus_main, test_baud_switch_reapply_same_baud_keeps_handshake)
{
	struct remappr_link_profile prof;
	uint8_t reqbuf[16];
	uint16_t reqlen = 0;

	remappr_link_profile_default(&prof);
	prof.usart_baud = 1250000U; /* a new target: re-arms, REQ goes out */
	zassert_ok(remappr_node_bus_apply_link_profile(&prof), "apply link profile");
	inject_hello_caps(10, REMAPPR_NODE_CAP_BAUD_SWITCH);
	(void)tx_has_control(REMAPPR_PKT_NONE);
	k_sleep(K_MSEC(80));
	zassert_true(tx_get_control(REMAPPR_PKT_BAUD_SWITCH_REQ, reqbuf, &reqlen),
		     "node did not initiate a REQ for the new baud");
	zassert_equal(rd_le32(reqbuf), 1250000U, "REQ proposes the new baud");

	/* Same profile again, well inside the 300 ms ACK window: no new REQ. */
	(void)tx_has_control(REMAPPR_PKT_NONE);
	zassert_ok(remappr_node_bus_apply_link_profile(&prof), "re-apply");
	k_sleep(K_MSEC(80));
	zassert_false(tx_has_control(REMAPPR_PKT_BAUD_SWITCH_REQ),
		      "re-applying the same baud restarted the handshake");
}
#endif /* CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH */

/* A relayed reply chain (cluster_relay.c member_send) waits for TX room: a burst
 * from a thread above the node bus fills the queue, which then drains. */
ZTEST(node_bus_main, test_tx_room_ends_and_comes_back)
{
	const uint8_t payload[69] = {0};
	int n = 0;

	while (remappr_node_bus_tx_room() && n <= CONFIG_REMAPPR_NODE_BUS_TX_DEPTH) {
		zassert_ok(remappr_node_bus_broadcast_control(REMAPPR_PKT_RUCP_RELAY, payload,
							      sizeof(payload)));
		n++;
	}
	zassert_true(n > 0 && n <= CONFIG_REMAPPR_NODE_BUS_TX_DEPTH, "%d frames fit", n);
	for (int ms = 0; ms < 50 && !remappr_node_bus_tx_room(); ms++) {
		k_msleep(1);
	}
	zassert_true(remappr_node_bus_tx_room(), "the node-bus thread drained a slot");
}

ZTEST_SUITE(node_bus_main, NULL, nb_setup, NULL, NULL, NULL);
#endif /* CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH */

#else /* child role */

ZTEST(node_bus_node, test_child_join_and_upstream_forward)
{
	const uint16_t my_id = 3;

#if !IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	/* Not joined yet: there is no short-id to stamp, so nothing goes upstream
	 * (a frame with src 0 would reach a coordinator that cannot place it). A
	 * failover build runs this suite after its own, from a joined/degraded node. */
	struct remappr_input_event early = {
		.kind = REMAPPR_INPUT_KEY, .pressed = true, .input_id = 0x0041,
	};

	zassert_false(remappr_node_bus_port_ready(0), "precondition: not joined");
	zassert_equal(remappr_node_bus_submit_input(&early), -EAGAIN,
		      "an unjoined child must not forward input");
#endif

	/* Main's HELLO -> child negotiates and replies with its own HELLO. */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: select physical forwarding, let any boot-time (mode-B)
	 * detect-HELLO drain, then flush so the reply we decode reflects the
	 * negotiated position capability. */
	zassert_ok(remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_PHYSICAL),
		   "set mode-A");
	k_sleep(K_MSEC(40));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain pre-mode-A TX */
	/* fwd_mode is PHYSICAL, but no upstream has advertised CAP_POSITION yet — the
	 * capability is negotiated per link, not unilateral — so mode A is not active. */
	zassert_false(remappr_node_bus_position_mode_active(),
		      "position mode needs the upstream capability too");
	/* The parent advertises CAP_POSITION so the link negotiates mode A. */
	inject_hello_pos(0, nb_pos_uid, sizeof(nb_pos_uid));
#else
	inject_hello(0);
#endif
	k_sleep(K_MSEC(60));

	/* Decode the child's HELLO reply and check the §N4c position capability:
	 * a mode-A build advertises it, a mode-B build never does (byte-identical). */
	uint8_t hello_pl[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t hello_len = 0;
	zassert_true(tx_get_control(REMAPPR_PKT_HELLO, hello_pl, &hello_len),
		     "child did not reply HELLO");

	struct remappr_hello adv;
	zassert_equal(remappr_hello_decode(hello_pl, hello_len, &adv),
		      REMAPPR_NP_OK, "child HELLO decode");
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	zassert_true(adv.caps & REMAPPR_NODE_CAP_POSITION,
		     "mode-A child must advertise the position capability");
#else
	zassert_false(adv.caps & REMAPPR_NODE_CAP_POSITION,
		      "mode-B build must not advertise the position capability");
#endif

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

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* Parent advertised CAP_POSITION + our fwd_mode is PHYSICAL + the upstream is
	 * up => the follower now emits raw positions (mode A active). */
	zassert_true(remappr_node_bus_position_mode_active(),
		     "negotiated position mode must be active after join");
#endif

#if !IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* A parent that greets again tells a joined child what it takes now (§9.3). */
	static const uint32_t caps[] = {REMAPPR_NODE_CAP_MOTION, 0U};

	for (size_t i = 0U; i < ARRAY_SIZE(caps); i++) {
		const struct remappr_hello again = {
			.proto_min = REMAPPR_NODE_PROTO_VERSION,
			.proto_max = REMAPPR_NODE_PROTO_VERSION,
			.caps = caps[i],
			.port_count = 1,
			.max_baud = 1000000,
		};
		uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
		const int pn = remappr_hello_encode(&again, pl, sizeof(pl));

		zassert_true(pn > 0);
		inject_control(REMAPPR_PKT_HELLO, 0, pl, (uint16_t)pn);
		k_sleep(K_MSEC(40));
		zassert_equal(remappr_node_bus_upstream_caps(), caps[i]);
		zassert_true(remappr_node_bus_port_ready(0), "a greeting took the link down");
	}
#endif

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
	/* Time-sync converged => submit_input stamps a root-clock timestamp (16 µs
	 * ticks, §23) in mode A and mode B alike (§5.10, the latency histograms);
	 * non-zero given the tens of ms elapsed since boot. */
	zassert_not_equal(fwd.timestamp, 0,
			  "a forward must carry a root-clock timestamp");
	zassert_true(remappr_input_event_age_us(fwd.timestamp,
						remappr_node_bus_cluster_now_us()) < 100000U,
		     "a fresh edge must not read as old");

	/* An edge captured 200 ms before its submit (it waited in the run loop) is
	 * stamped with the capture time, so the coordinator ages it from the press. */
	local.pressed = false;
	zassert_ok(remappr_node_bus_submit_input_aged(&local, 200000U), "aged submit failed");
	k_sleep(K_MSEC(40));
	zassert_true(tx_first_input(&fwd), "aged input not forwarded upstream");
	zassert_false(fwd.pressed, "expected the release");

	uint32_t age = remappr_input_event_age_us(fwd.timestamp,
						  remappr_node_bus_cluster_now_us());

	zassert_true(age >= 200000U && age < 300000U,
		     "aged edge stamped %u us old, want 200 ms + transit", age);

	/* The parent re-HELLOs to refresh its caps (after a COMMIT or a role
	 * change) and sends nothing more: we stay joined and keep forwarding. We
	 * used to drop to HELLO_SENT and refuse every input until a reset. */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	inject_hello_pos(0, nb_pos_uid, sizeof(nb_pos_uid));
#else
	inject_hello(0);
#endif
	k_sleep(K_MSEC(40));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO), "no HELLO reply to the refresh");
	zassert_true(remappr_node_bus_port_ready(0), "a caps refresh must not unjoin us");
	local.pressed = true;
	zassert_ok(remappr_node_bus_submit_input(&local), "input refused after a caps refresh");
	k_sleep(K_MSEC(40));
	zassert_true(tx_first_input(&fwd), "input not forwarded after a caps refresh");
	zassert_equal(fwd.src, my_id, "short-id lost across a caps refresh");

	/* The parent reboots inside the heartbeat timeout (we never depart) and
	 * re-joins us: its clock restarted, so the true offset jumped by its old
	 * uptime. The rejoin's first sample must be adopted outright — blended into
	 * the stale estimate (EMA, 1/4 per resync) the cluster clock stayed off by
	 * most of the jump for tens of seconds, and every mode-A tap aged into a
	 * hold. */
	const int64_t jump_us = 100000000; /* 100 s */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	inject_hello_pos(0, nb_pos_uid, sizeof(nb_pos_uid));
#else
	inject_hello(0);
#endif
	k_sleep(K_MSEC(40));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain: the greeting started a sync, NODE_INFO a new one */
	inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(40));
	zassert_true(tx_get_control(REMAPPR_PKT_TIME_SYNC, reqbuf, &reqlen),
		     "rejoin did not send a SYNC_REQ");
	zassert_equal(remappr_sync_req_decode(reqbuf, reqlen, &req), REMAPPR_NP_OK);

	struct remappr_sync_resp resp2 = {
		.t1 = req.t1,
		.t2 = (uint32_t)(req.t1 + 50 + jump_us),
		.t3 = (uint32_t)(req.t1 + 60 + jump_us),
		.parent_root_offset = 0,
	};

	rn = remappr_sync_resp_encode(&resp2, respbuf, sizeof(respbuf));
	zassert_equal(rn, REMAPPR_SYNC_RESP_WIRE);
	inject_control(REMAPPR_PKT_TIME_SYNC, 0, respbuf, (uint16_t)rn);
	k_sleep(K_MSEC(60));
	zassert_true(remappr_node_bus_port_ready(0), "rejoin did not reach READY");

	int32_t ahead_ms = (int32_t)(remappr_node_bus_cluster_now_ms() - k_uptime_get_32());

	zassert_within(ahead_ms, (int32_t)(jump_us / 1000), 1000,
		       "rejoin must adopt the restarted parent's offset (got %d ms)",
		       ahead_ms);

	/* leave no key down for the tests after this one */
	local.pressed = false;
	zassert_ok(remappr_node_bus_submit_input(&local));
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
/* The parent (re)joins us under short-id @p id, without our departing first. */
static void join_as(uint16_t id)
{
	const uint8_t assign[4] = {(uint8_t)id, (uint8_t)(id >> 8), 1, 0};
	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;
	struct remappr_sync_req req;

	nb_hello_caps = REMAPPR_NODE_CAP_INPUT_REFRESH;
	inject_hello(0);
	k_sleep(K_MSEC(40));
	nb_hello_caps = 0U;
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain */
	inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(40));
	zassert_true(tx_get_control(REMAPPR_PKT_TIME_SYNC, buf, &len), "no SYNC_REQ");
	zassert_equal(remappr_sync_req_decode(buf, len, &req), REMAPPR_NP_OK);

	const struct remappr_sync_resp resp = {.t1 = req.t1, .t2 = req.t1, .t3 = req.t1};

	inject_control(REMAPPR_PKT_TIME_SYNC, 0, buf,
		       (uint16_t)remappr_sync_resp_encode(&resp, buf, sizeof(buf)));
	k_sleep(K_MSEC(60));
	zassert_true(remappr_node_bus_port_ready(0), "not joined");
}

/* The held-key set we advertise next. @return its count. */
static uint8_t next_snapshot(uint8_t *payload)
{
	uint16_t len = 0;

	inject_control(REMAPPR_PKT_HEARTBEAT, 0, (uint8_t[4]){0}, 4); /* the parent is alive */
	k_sleep(K_MSEC(20)); /* what was queued before goes out */
	(void)tx_has_control(REMAPPR_PKT_NONE);
	k_sleep(K_MSEC(2 * CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH_MS));
	zassert_true(tx_get_control(REMAPPR_PKT_STATE_SNAPSHOT, payload, &len), "no snapshot");
	zassert_equal(len, 1U + 3U * payload[0]);
	return payload[0];
}

static void own_key(uint16_t usage, bool pressed)
{
	const struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_KEY, .pressed = pressed, .input_id = usage,
	};

	zassert_ok(remappr_node_bus_submit_input(&ev));
}

/* A coordinator that restarts may give us another short-id while a key is down. The
 * snapshot brings the key back under the new id, and its release ends it: kept under
 * the old id, no release matched and the coordinator held the key for good. */
ZTEST(node_bus_node, test_held_key_follows_a_new_short_id)
{
	uint8_t snap[REMAPPR_CTRL_MAX_PAYLOAD];

	join_as(3);
	own_key(0x1E, true);
	zassert_equal(next_snapshot(snap), 1);
	zassert_mem_equal(&snap[1], ((uint8_t[]){3, 0x1E, 0}), 3);

	join_as(5);
	zassert_equal(next_snapshot(snap), 1, "a held key comes back after the rejoin");
	zassert_mem_equal(&snap[1], ((uint8_t[]){5, 0x1E, 0}), 3, "from src %u", snap[1]);
	own_key(0x1E, false);
	zassert_equal(next_snapshot(snap), 0, "still advertised after its release");
}

/* The forwarder dropped its record (a role or uplink change): no release will come. */
ZTEST(node_bus_node, test_forgotten_held_keys_are_not_advertised)
{
	uint8_t snap[REMAPPR_CTRL_MAX_PAYLOAD];

	join_as(3);
	own_key(0x1E, true);
	own_key(0x1F, true);
	zassert_equal(next_snapshot(snap), 2);
	remappr_node_bus_forget_held();
	zassert_equal(next_snapshot(snap), 0);
	own_key(0x1F, true); /* still down: the forwarder sends it again */
	zassert_equal(next_snapshot(snap), 1);
	own_key(0x1F, false);
	zassert_equal(next_snapshot(snap), 0);
}
#endif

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

/* §N4c mode-A fwd_mode setter: accepted when POSITION_FWD is compiled in, -ENOTSUP
 * otherwise. Pure accessor — touches no bus state, restores mode B at the end. */
ZTEST(node_bus_node, test_fwd_mode_setter)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	zassert_ok(remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_PHYSICAL),
		   "mode-A accepted when enabled");
	zassert_ok(remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_RESOLVED),
		   "mode-B accepted when enabled");
#else
	zassert_equal(remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_PHYSICAL),
		      -ENOTSUP, "disabled build must reject with -ENOTSUP");
#endif
}

/* A member that starts just after its coordinator misses the coordinator's HELLO, and
 * its own first HELLO gets it a short-id. It must not join on that: it would know
 * neither the coordinator's capabilities nor its version, and nothing sends them again.
 * The coordinator takes its silence for a lost member and starts over with a HELLO
 * (test_join_forward_and_departure, "lost again mid-join"). */
ZTEST(node_bus_node, test_short_id_waits_for_the_parents_hello)
{
	const uint8_t assign[4] = {6, 0, 1, 0};

	remappr_node_bus_set_detect(0, false);
	k_sleep(K_MSEC(60));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain */
	remappr_node_bus_set_detect(0, true);
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS + 60));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO), "a starting member sends its HELLO");

	/* The second round: the coordinator's next HELLO was lost too. */
	for (int round = 0; round < 2; round++) {
		inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
		k_sleep(K_MSEC(40));
		zassert_equal(remappr_node_bus_upstream_caps(), 0U, "no HELLO came yet");
		zassert_false(tx_has_control(REMAPPR_PKT_TIME_SYNC),
			      "joined a parent it knows nothing about (round %d)", round);
	}

	nb_hello_caps = REMAPPR_NODE_CAP_MOTION;
	nb_hello_major = 0xFEU; /* not ours */
	inject_hello(0);
	nb_hello_caps = 0U;
	nb_hello_major = 0xFFU;
	k_sleep(K_MSEC(40));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO), "no answer to the parent's HELLO");
	inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(40));
	zassert_true(tx_has_control(REMAPPR_PKT_TIME_SYNC), "the join must go on now");
	zassert_true(remappr_node_bus_upstream_caps() & REMAPPR_NODE_CAP_MOTION);
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	zassert_false(remappr_cluster_coordinator_major_ok(), "the parent's version is not known");
	inject_hello(0); /* a parent that names no version, for the tests after this one */
	k_sleep(K_MSEC(40));
	zassert_true(remappr_cluster_coordinator_major_ok());
#endif
}

ZTEST_SUITE(node_bus_node, NULL, nb_setup, NULL, NULL, NULL);

#if defined(CONFIG_REMAPPR_NODE_BUS_FAILOVER)

/* ---- §N5a role failover (degrade-only) ----------------------------------- */

static volatile uint8_t fo_role_events;
static volatile uint8_t fo_last_role;

static void fo_role_cb(uint8_t role)
{
	fo_role_events++;
	fo_last_role = role;
}

REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(fo_role, fo_role_cb);

/* A second observer: the role reaches every one in the list, not one slot. */
static volatile uint8_t fo_second_events;
static volatile uint8_t fo_second_role;

static void fo_second_cb(uint8_t role)
{
	fo_second_events++;
	fo_second_role = role;
}

REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(fo_second, fo_second_cb);

/* Like inject_hello, but advertises the ROLE_STATUS cap so the node parses our
 * HEARTBEAT status tail (the default inject_hello sends caps=0, which suppresses
 * the tail — including the BUSY flag). */
static void fo_inject_hello_caps(uint16_t src)
{
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		.caps = REMAPPR_NODE_CAP_ROLE_STATUS,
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

/* A parent HEARTBEAT carrying the §N4b-2 status tail; `busy` raises the degrade
 * hold-off flag. Base (config-sync off) = 4-byte config hash, then the
 * {role, term, flags} tail. */
static void fo_inject_heartbeat(uint16_t src, bool busy)
{
	uint8_t pl[4 + REMAPPR_NODE_HB_STATUS_TAIL_LEN] = {0};

	pl[4] = 1U;                                    /* role = coordinator */
	pl[7] = busy ? REMAPPR_NODE_HB_FLAG_BUSY : 0U; /* flags */
	inject_control(REMAPPR_PKT_HEARTBEAT, src, pl, sizeof(pl));
}

/* Drive the upstream port to READY as a clean follower. If a prior test left the
 * node degraded, the rejoin + hysteresis wait below demotes it back first. */
static void fo_drive_ready(uint16_t my_id)
{
	/* Start from an empty emul TX FIFO: the silent stretches these tests wait
	 * out fill it with heartbeats (and a degraded node's roster flood), and a
	 * 256 B overflow flush could swallow the HELLO reply checked below. */
	(void)tx_has_control(REMAPPR_PKT_NONE);
	fo_inject_hello_caps(0);
	k_sleep(K_MSEC(60));
	zassert_true(tx_has_control(REMAPPR_PKT_HELLO), "no HELLO reply");

	uint8_t assign[4] = {(uint8_t)my_id, (uint8_t)(my_id >> 8), 1, 0};
	inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(40));

	uint8_t reqbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t reqlen = 0;
	zassert_true(tx_get_control(REMAPPR_PKT_TIME_SYNC, reqbuf, &reqlen),
		     "no SYNC_REQ from child");

	struct remappr_sync_req req;
	zassert_equal(remappr_sync_req_decode(reqbuf, reqlen, &req),
		      REMAPPR_NP_OK, "SYNC_REQ decode");

	struct remappr_sync_resp resp = {
		.t1 = req.t1, .t2 = req.t1 + 50, .t3 = req.t1 + 60,
	};
	uint8_t respbuf[REMAPPR_SYNC_RESP_WIRE];
	int rn = remappr_sync_resp_encode(&resp, respbuf, sizeof(respbuf));

	inject_control(REMAPPR_PKT_TIME_SYNC, 0, respbuf, (uint16_t)rn);
	k_sleep(K_MSEC(60));
	zassert_true(remappr_node_bus_port_ready(0), "child not READY");

	/* Let any lingering degrade (a prior test) demote back to follower. */
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_REJOIN_HYSTERESIS_MS + 60));

	/* A normal (non-BUSY) parent heartbeat: refresh liveness and clear any BUSY
	 * flag a prior test left in peer state, so the base departure threshold — not
	 * the extended BUSY grace — governs the silence that follows. */
	fo_inject_heartbeat(0, false);
	k_sleep(K_MSEC(20));
	zassert_false(remappr_node_bus_is_main(),
		      "expected a clean follower start");
}

/* Losing the coordinator (upstream silent past the departure threshold) promotes
 * the follower to standalone-main and fires the role-transition event; when the
 * coordinator returns and the uplink restabilizes, it demotes back to follower. */
ZTEST(node_bus_failover, test_parent_loss_degrades_then_rejoins)
{
	fo_drive_ready(3);
	fo_role_events = 0;
	fo_second_events = 0;

	/* Coordinator goes silent (no injects). Past the base departure threshold
	 * the follower promotes itself to standalone-main. */
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + 120));
	zassert_true(remappr_node_bus_is_main(),
		     "follower did not degrade to standalone-main");
	zassert_true(remappr_node_bus_role() & REMAPPR_ROLE_CLUSTER_MAIN,
		     "degraded role should carry CLUSTER_MAIN");
	zassert_true(fo_role_events >= 1, "no role-transition event on degrade");
	zassert_equal(fo_last_role, (uint8_t)REMAPPR_ROLE_CLUSTER_MAIN,
		      "degrade event should report coordinator");
	zassert_equal(fo_second_events, fo_role_events,
		      "every role observer hears each transition");
	zassert_equal(fo_second_role, (uint8_t)REMAPPR_ROLE_CLUSTER_MAIN,
		      "the second observer got the same role");

	/* Coordinator returns: the child rejoins and, once stable past the
	 * hysteresis window, demotes back to follower. */
	fo_role_events = 0;
	fo_drive_ready(3);
	zassert_false(remappr_node_bus_is_main(),
		      "did not demote back to follower after rejoin");
	zassert_true(fo_role_events >= 1, "no role-transition event on rejoin");
	zassert_equal(fo_last_role, (uint8_t)REMAPPR_ROLE_FOLLOWER,
		      "rejoin event should report follower");
	zassert_equal(fo_second_role, (uint8_t)REMAPPR_ROLE_FOLLOWER,
		      "the second observer heard the rejoin too");
}

/* A coordinator that flagged BUSY (a planned flash-erase/sleep stall) earns the
 * extended departure grace: the follower does not degrade within the base
 * threshold, only once the longer BUSY threshold elapses. */
ZTEST(node_bus_failover, test_busy_defers_degrade)
{
	fo_drive_ready(3);

	/* Last heard from the parent: a BUSY heartbeat → the watcher switches to
	 * the BUSY threshold rather than the base one. */
	fo_inject_heartbeat(0, true);
	k_sleep(K_MSEC(40));

	/* Past the BASE threshold but within the BUSY grace — must NOT degrade. */
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + 80));
	zassert_false(remappr_node_bus_is_main(),
		      "BUSY grace should defer the degrade past the base threshold");

	/* Past the BUSY grace — now it degrades. */
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_BUSY_TIMEOUT_MS));
	zassert_true(remappr_node_bus_is_main(),
		     "should degrade once the BUSY grace elapses");

	/* Restore a clean follower state for suite order-independence. */
	fo_drive_ready(3);
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* On HW (U5A5 coordinator, U575 follower) a coordinator stall made the follower
 * degrade; it then answered the returning coordinator's HELLO while still
 * standalone-main, without CAP_POSITION, so the coordinator never learned its
 * UID. Once it demoted it forwarded raw positions, which the coordinator read as
 * HID usages. Upstream, the cap must follow the configured mode. */
ZTEST(node_bus_failover, test_degraded_rejoin_hello_keeps_position_cap)
{
	zassert_ok(remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_PHYSICAL));
	fo_drive_ready(3);

	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + 120));
	zassert_true(remappr_node_bus_is_main(), "follower did not degrade");

	(void)tx_has_control(REMAPPR_PKT_NONE);
	fo_inject_hello_caps(0);
	k_sleep(K_MSEC(60));

	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;
	struct remappr_hello reply;

	zassert_true(tx_get_control(REMAPPR_PKT_HELLO, buf, &len), "no HELLO reply");
	zassert_equal(remappr_hello_decode(buf, len, &reply), REMAPPR_NP_OK);
	zassert_true(reply.caps & REMAPPR_NODE_CAP_POSITION,
		     "degraded follower's upstream HELLO dropped CAP_POSITION");

	fo_drive_ready(3); /* demote back for the next test */
	zassert_ok(remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_RESOLVED));
}
#endif

ZTEST_SUITE(node_bus_failover, NULL, nb_setup, NULL, NULL, NULL);

#endif /* CONFIG_REMAPPR_NODE_BUS_FAILOVER */

#endif /* CONFIG_REMAPPR_NODE_BUS_MAIN */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECT_MAC)
/* §6 (N5b) election/roster MAC — direct round-trip of the internal helpers
 * (node_bus_elect_mac.c) that the send/receive hooks call. Forward-declared
 * (they are node-bus-internal glue, linked from the library). */
int  nb_elect_mac_append(uint8_t type, uint8_t *payload, uint16_t *len,
			 uint16_t cap);
bool nb_elect_mac_ok(uint8_t type, const uint8_t *payload, uint16_t len);

ZTEST(node_bus_elect_mac, test_mac_roundtrip_and_rejects)
{
	const uint8_t psk[REMAPPR_CLUSTER_PSK_LEN] = {
		0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
		0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f};
	const uint8_t psk2[REMAPPR_CLUSTER_PSK_LEN] = {0};
	uint8_t buf[64];
	uint16_t len;

	/* No PSK: append is a no-op and verify accepts as-is (unauth cluster). */
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
	memset(buf, 0xAB, 8);
	len = 8;
	zassert_equal(nb_elect_mac_append(REMAPPR_PKT_ELECTION_OFFER, buf, &len,
					  sizeof(buf)), 0);
	zassert_equal(len, 8, "no PSK -> no tag appended");
	zassert_true(nb_elect_mac_ok(REMAPPR_PKT_ELECTION_OFFER, buf, len),
		     "no PSK -> accept as-is");

	/* Provision a PSK: append adds the tag; a valid tag verifies. */
	zassert_equal(remappr_node_bus_set_cluster_psk(psk, sizeof(psk)), 0);
	memset(buf, 0xAB, 8);
	len = 8;
	zassert_equal(nb_elect_mac_append(REMAPPR_PKT_ELECTION_OFFER, buf, &len,
					  sizeof(buf)), 0);
	zassert_equal(len, 8U + REMAPPR_ELECT_MAC_LEN, "PSK -> tag appended");
	zassert_true(nb_elect_mac_ok(REMAPPR_PKT_ELECTION_OFFER, buf, len),
		     "valid tag verifies");

	/* A tampered body is rejected. */
	buf[0] ^= 0xFFU;
	zassert_false(nb_elect_mac_ok(REMAPPR_PKT_ELECTION_OFFER, buf, len),
		      "tampered body rejected");
	buf[0] ^= 0xFFU;

	/* The message type is bound into the tag: same bytes, different type. */
	zassert_false(nb_elect_mac_ok(REMAPPR_PKT_ROLE_ANNOUNCE, buf, len),
		      "cross-type replay rejected");

	/* A held PSK requires a tag: a bare (tag-less) message is rejected. */
	zassert_false(nb_elect_mac_ok(REMAPPR_PKT_ELECTION_OFFER, buf, 8),
		      "missing tag rejected under PSK");

	/* A different key rejects the tag (default-loser: a keyless/rogue peer). */
	zassert_equal(remappr_node_bus_set_cluster_psk(psk2, sizeof(psk2)), 0);
	zassert_false(nb_elect_mac_ok(REMAPPR_PKT_ELECTION_OFFER, buf, len),
		      "wrong key rejected");

	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
}

ZTEST_SUITE(node_bus_elect_mac, NULL, NULL, NULL, NULL, NULL);
#endif /* CONFIG_REMAPPR_NODE_BUS_ELECT_MAC */

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)
/* Device JSON v2 F7: the device-made cluster key. Drives the internal hooks
 * directly, like the elect_mac suite; port 0 is this suite's UART (unsealed). */
#include "../../../subsys/remappr/node_bus/node_bus_internal.h"
#include <remappr/crypto_core.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>

ZTEST(node_bus_key_device, test_mint_and_sealed_only_transfer)
{
	const uint8_t *psk;
	uint8_t minted[REMAPPR_CLUSTER_PSK_LEN];
	uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE] = {7, 0, 0, 0};
	struct nb_port *p = &nb_ports[0];
	const struct remappr_clink_ops *was_link = p->link;
	const enum nb_direction was_dir = p->dir;
	static struct remappr_clink_ops sealed;

	memset(&rec[4], 0x5A, REMAPPR_CLUSTER_PSK_LEN);

	/* An uncontested node wins its election, then makes a key, once. */
	for (int i = 0; i < 50 && !remappr_node_bus_is_main(); i++) {
		k_sleep(K_MSEC(20));
	}
	zassert_true(remappr_node_bus_is_main(), "precondition: coordinator");
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
	nb_ckey_mint_if_none();
	zassert_true(nb_cluster_psk_get(&psk), "a coordinator mints a key");
	memcpy(minted, psk, sizeof(minted));
	nb_ckey_mint_if_none();
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_mem_equal(psk, minted, sizeof(minted), "minted only once");

	/* A key on the cleartext UART is refused, down- or upstream. */
	nb_ckey_on_xfer(p, rec, sizeof(rec));
	p->dir = NB_UPSTREAM;
	nb_ckey_on_xfer(p, rec, sizeof(rec));
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_mem_equal(psk, minted, sizeof(minted), "cleartext port refused");

	/* From the parent on a sealed link it is taken; a short one is not. */
	sealed = *was_link;
	sealed.sealed = true;
	p->link = &sealed;
	nb_ckey_on_xfer(p, rec, sizeof(rec) - 1U);
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_mem_equal(psk, minted, sizeof(minted), "short payload refused");
	nb_ckey_on_xfer(p, rec, sizeof(rec));
	p->link = was_link;
	p->dir = was_dir;
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_mem_equal(psk, &rec[4], REMAPPR_CLUSTER_PSK_LEN, "sealed parent key adopted");

	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
}

/* The wire key both ends derive (mirrors node_bus_cluster_key.c). */
static psa_key_id_t ckey_test_aes(psa_key_id_t priv, const uint8_t *peer,
				  const uint8_t *child_pub, const uint8_t *parent_pub)
{
	uint8_t salt[64], k[16];
	psa_key_id_t aes = PSA_KEY_ID_NULL;

	memcpy(salt, child_pub, 32);
	memcpy(&salt[32], parent_pub, 32);
	zassert_ok(remappr_crypto_ecdh_hkdf(priv, peer, salt, sizeof(salt),
					    "remappr-ckey-wire v1", k, sizeof(k)));
	zassert_ok(remappr_crypto_import_aes128_ccm(k, 16, &aes));
	return aes;
}

ZTEST(node_bus_key_device, test_wired_exchange_both_ways)
{
	static const uint8_t nonce[13];
	const uint8_t aad = REMAPPR_PKT_CLUSTER_KEY_SEALED;
	struct nb_port *p = &nb_ports[0];
	const enum nb_direction was_dir = p->dir;
	const enum remappr_join_state was_join = p->join.state;
	const enum nb_child_state was_child = p->child;
	const uint8_t *psk;
	uint8_t held[REMAPPR_CLUSTER_PSK_LEN];
	uint8_t pub[32], pl[REMAPPR_CTRL_MAX_PAYLOAD], rec[REMAPPR_CLUSTER_KEY_WIRE];
	uint16_t len = 0;
	size_t n = 0;
	psa_key_id_t priv = PSA_KEY_ID_NULL, aes;

	zassert_ok(remappr_crypto_init());
	nb_ckey_test_forget(); /* the suite before cleared the MAC key, not ours */
	nb_ckey_mint_if_none();
	zassert_true(nb_cluster_psk_get(&psk), "precondition: a key is held");
	memcpy(held, psk, sizeof(held));

	/* Parent side: a neighbour on the wire asks; the reply opens to our key. */
	p->dir = NB_DOWNSTREAM;
	p->join.state = REMAPPR_JOIN_READY;
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain */
	zassert_ok(remappr_crypto_gen_x25519(&priv));
	zassert_ok(remappr_crypto_export_x25519_public(priv, pub));
	nb_ckey_on_req(p, pub, sizeof(pub));
	k_sleep(K_MSEC(20));
	zassert_true(tx_get_control(REMAPPR_PKT_CLUSTER_KEY_SEALED, pl, &len), "no sealed reply");
	zassert_equal(len, REMAPPR_CLUSTER_KEY_SEALED_WIRE);
	aes = ckey_test_aes(priv, pl, pub, pl);
	zassert_ok(remappr_crypto_aead_ccm_open(aes, 16, nonce, sizeof(nonce), &aad, 1, &pl[32],
						len - 32U, rec, sizeof(rec), &n));
	zassert_mem_equal(&rec[4], held, sizeof(held), "the sealed key is ours");
	remappr_crypto_destroy_key(aes);
	remappr_crypto_destroy_key(priv);

	/* Child side: keyless, it asks; a reply sealed to its request is adopted,
	 * a tampered one is not. */
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
	p->dir = NB_UPSTREAM;
	p->child = NB_CHILD_READY;
	nb_ckey_test_forget();
	(void)tx_has_control(REMAPPR_PKT_NONE);
	nb_ckey_on_beacon(p, REMAPPR_BEACON_WIRE + REMAPPR_ELECT_MAC_LEN, true,
			  k_uptime_get_32());
	k_sleep(K_MSEC(20));
	zassert_true(tx_get_control(REMAPPR_PKT_CLUSTER_KEY_REQ, pl, &len), "no request");
	zassert_equal(len, REMAPPR_CLUSTER_KEY_REQ_WIRE);
	memcpy(pub, pl, 32); /* the child's public key */

	uint8_t reply[REMAPPR_CLUSTER_KEY_SEALED_WIRE];

	memset(rec, 0x33, sizeof(rec));
	zassert_ok(remappr_crypto_gen_x25519(&priv));
	zassert_ok(remappr_crypto_export_x25519_public(priv, reply));
	aes = ckey_test_aes(priv, pub, pub, reply);
	zassert_ok(remappr_crypto_aead_ccm_seal(aes, 16, nonce, sizeof(nonce), &aad, 1, rec,
						sizeof(rec), &reply[32], sizeof(reply) - 32U, &n));
	remappr_crypto_destroy_key(aes);
	remappr_crypto_destroy_key(priv);

	reply[40] ^= 1U;
	nb_ckey_on_sealed(p, reply, sizeof(reply));
	zassert_false(nb_cluster_psk_get(&psk), "a tampered reply is refused");
	reply[40] ^= 1U;
	nb_ckey_on_sealed(p, reply, sizeof(reply));
	zassert_true(nb_cluster_psk_get(&psk), "the sealed reply is adopted");
	zassert_mem_equal(psk, &rec[4], REMAPPR_CLUSTER_PSK_LEN);

	p->dir = was_dir;
	p->join.state = was_join;
	p->child = was_child;
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
}

static int ckey_stored_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
			  void *param)
{
	ARG_UNUSED(key);
	if (len == REMAPPR_CLUSTER_KEY_WIRE) {
		(void)read_cb(cb_arg, param, len);
	}
	return 0;
}

/* F7-Q7: removing a member makes a new key (epoch + 1) and sends it on the
 * sealed ports; adding a member, or a member's link dropping, does not. */
ZTEST(node_bus_key_device, test_rekey_on_remove_only)
{
	struct nb_port *p = &nb_ports[0];
	const struct remappr_clink_ops *was_link = p->link;
	const enum nb_direction was_dir = p->dir;
	static struct remappr_clink_ops sealed;
	const uint8_t *psk;
	uint8_t first[REMAPPR_CLUSTER_PSK_LEN], after_add[REMAPPR_CLUSTER_PSK_LEN];
	uint8_t second[REMAPPR_CLUSTER_PSK_LEN];
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD], stored[REMAPPR_CLUSTER_KEY_WIRE] = {0};
	uint16_t len = 0;
	bool rekeyed, sent;

	zassert_true(remappr_node_bus_is_main(), "precondition: coordinator");
	nb_ckey_test_forget();
	nb_ckey_mint_if_none();
	zassert_true(nb_cluster_psk_get(&psk));
	memcpy(first, psk, sizeof(first));

	/* A new member, then its link dropping: neither is a removal. */
	nb_roster_on_member(0x42);
	(void)nb_roster_drop_member(0x42);
	(void)nb_cluster_psk_get(&psk);
	memcpy(after_add, psk, sizeof(after_add));
	zassert_mem_equal(after_add, first, sizeof(first), "an add or a drop keeps the key");

	/* A removal, with port 0 as a sealed joined child. This suite's UART has
	 * no live peer (its heartbeat departs it), so the port is set and the
	 * re-key run with the scheduler held. */
	k_sleep(K_MSEC(50));
	for (int i = 0; i < 8; i++) {
		(void)tx_has_control(REMAPPR_PKT_NONE); /* drain the add's flood */
	}
	sealed = *was_link;
	sealed.sealed = true;
	k_sched_lock();
	p->link = &sealed;
	p->dir = NB_DOWNSTREAM;
	p->join.state = REMAPPR_JOIN_READY;
	rekeyed = nb_ckey_rekey();
	p->link = was_link;
	p->dir = was_dir;
	k_sched_unlock();
	k_sleep(K_MSEC(20));
	sent = tx_get_control(REMAPPR_PKT_CLUSTER_KEY, pl, &len);

	zassert_true(rekeyed);
	zassert_true(sent, "the new key goes down the sealed port");
	zassert_equal(sys_get_le32(pl), 2U, "epoch + 1");
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_mem_equal(&pl[4], psk, REMAPPR_CLUSTER_PSK_LEN, "the sent key is the held one");
	zassert_true(memcmp(psk, first, sizeof(first)) != 0, "a new key");
	memcpy(second, psk, sizeof(second));

	/* The public request does it on the node_bus thread, and stores it. */
	zassert_ok(remappr_node_bus_request_rekey());
	k_sleep(K_MSEC(50));
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_true(memcmp(psk, second, sizeof(second)) != 0, "a new key again");
	zassert_ok(settings_load_subtree_direct("remappr/cluster/key", ckey_stored_cb, stored));
	zassert_equal(sys_get_le32(stored), 3U, "stored with its epoch");
	zassert_mem_equal(&stored[4], psk, REMAPPR_CLUSTER_PSK_LEN);
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
}

/* Answer the key request @p req as the neighbour would, with @p epoch and a key
 * of 16 x @p fill. */
static void ckey_test_answer(struct nb_port *p, const uint8_t *req, uint32_t epoch, uint8_t fill)
{
	static const uint8_t nonce[13];
	const uint8_t aad = REMAPPR_PKT_CLUSTER_KEY_SEALED;
	uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE], reply[REMAPPR_CLUSTER_KEY_SEALED_WIRE];
	psa_key_id_t priv = PSA_KEY_ID_NULL, aes;
	size_t n = 0;

	memset(rec, fill, sizeof(rec));
	sys_put_le32(epoch, rec);
	zassert_ok(remappr_crypto_gen_x25519(&priv));
	zassert_ok(remappr_crypto_export_x25519_public(priv, reply));
	aes = ckey_test_aes(priv, req, req, reply);
	zassert_ok(remappr_crypto_aead_ccm_seal(aes, 16, nonce, sizeof(nonce), &aad, 1, rec,
						sizeof(rec), &reply[32], sizeof(reply) - 32U, &n));
	remappr_crypto_destroy_key(aes);
	remappr_crypto_destroy_key(priv);
	nb_ckey_on_sealed(p, reply, sizeof(reply));
}

/* Two wired halves with different keys each elect themselves (HIL 2026-12-21: a
 * member that was off during a re-key never came back). So a coordinator asks
 * too, whatever the port direction, and the later epoch wins on both ends. */
ZTEST(node_bus_key_device, test_mismatch_newer_key_wins)
{
	const uint16_t len_mac = REMAPPR_BEACON_WIRE + REMAPPR_ELECT_MAC_LEN;
	struct nb_port *p = &nb_ports[0];
	const enum nb_direction was_dir = p->dir;
	uint32_t t = k_uptime_get_32();
	const uint8_t *psk;
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD], want[REMAPPR_CLUSTER_PSK_LEN];
	uint16_t len = 0;
	static const struct {
		uint32_t epoch;
		uint8_t fill, held;
		const char *why;
	} step[] = {
		{5U, 0x22, 0x22, "a later epoch is taken"},
		{4U, 0x99, 0x22, "an earlier one is not"},
		{5U, 0x11, 0x22, "same epoch: the smaller key loses"},
		{5U, 0x33, 0x33, "same epoch: the larger key wins"},
	};

	zassert_ok(remappr_crypto_init());
	zassert_true(remappr_node_bus_is_main(), "precondition: coordinator");
	nb_ckey_test_forget();
	nb_ckey_mint_if_none(); /* held, epoch 1 */
	k_sleep(K_MSEC(50));
	for (int i = 0; i < 8; i++) {
		(void)tx_has_control(REMAPPR_PKT_NONE); /* drain earlier floods */
	}

	/* A beacon our key verifies, or one with no MAC, asks nothing. */
	nb_ckey_on_beacon(p, len_mac, true, t);
	nb_ckey_on_beacon(p, REMAPPR_BEACON_WIRE, false, t);
	k_sleep(K_MSEC(20));
	zassert_false(tx_has_control(REMAPPR_PKT_CLUSTER_KEY_REQ), "no mismatch, no request");
	zassert_false(nb_ckey_hold_election(t));

	for (size_t i = 0; i < ARRAY_SIZE(step); i++) {
		p->dir = (i % 2U) ? NB_UPSTREAM : NB_DOWNSTREAM;
		t += 10000U; /* past the last request's gate */
		nb_ckey_on_beacon(p, len_mac, false, t);
		k_sleep(K_MSEC(20));
		zassert_true(tx_get_control(REMAPPR_PKT_CLUSTER_KEY_REQ, pl, &len), "asks (%zu)", i);
		zassert_equal(len, REMAPPR_CLUSTER_KEY_REQ_WIRE);
		ckey_test_answer(p, pl, step[i].epoch, step[i].fill);
		memset(want, step[i].held, sizeof(want));
		zassert_true(nb_cluster_psk_get(&psk));
		zassert_mem_equal(psk, want, sizeof(want), "%s", step[i].why);
	}
	/* A sealed link asks as well: the push misses a peer that was off. */
	static struct remappr_clink_ops sealed;
	const struct remappr_clink_ops *was_link = p->link;

	sealed = *was_link;
	sealed.sealed = true;
	p->link = &sealed;
	nb_ckey_on_beacon(p, len_mac, false, t + 10000U);
	k_sleep(K_MSEC(20));
	p->link = was_link;
	zassert_true(tx_has_control(REMAPPR_PKT_CLUSTER_KEY_REQ), "a sealed port asks");

	p->dir = was_dir;
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
	nb_ckey_test_forget();
}

/* A follower whose coordinator just turned the key holds its election while it
 * fetches the new one, but not for ever. */
ZTEST(node_bus_key_device, test_mismatch_holds_the_election)
{
	const uint16_t len_mac = REMAPPR_BEACON_WIRE + REMAPPR_ELECT_MAC_LEN;
	struct nb_port *p = &nb_ports[0];
	const uint32_t t = k_uptime_get_32();

	nb_ckey_test_forget();
	nb_ckey_mint_if_none();
	nb_ckey_on_beacon(p, len_mac, false, t);
	zassert_true(nb_ckey_hold_election(t + 2900U));
	nb_ckey_on_beacon(p, len_mac, false, t + 2900U); /* still failing: no extension */
	zassert_false(nb_ckey_hold_election(t + 3000U), "bounded");
	nb_ckey_on_beacon(p, len_mac, true, t + 3100U);
	nb_ckey_on_beacon(p, len_mac, false, t + 3200U);
	zassert_true(nb_ckey_hold_election(t + 3300U), "a later turn holds again");
	nb_ckey_on_beacon(p, len_mac, true, t + 3400U);
	zassert_false(nb_ckey_hold_election(t + 3400U), "a good beacon ends it");
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
	nb_ckey_test_forget();
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FORGET)
/* No peer link in this suite: count the bond drops instead. */
static int peer_forgets;

int remappr_peer_forget(void)
{
	peer_forgets++;
	return 0;
}

/* CLUSTER.FORGET (F7, rulings F-a..F-i): a sealed direct member is told, its
 * bond dropped after the grace, and the key turned; a wired member is refused;
 * an unknown id is refused; the peer id works with no peer linked. */
ZTEST(node_bus_key_device, test_forget_member)
{
	struct nb_port *p = &nb_ports[0];
	const struct remappr_clink_ops *was_link = p->link;
	const enum nb_direction was_dir = p->dir;
	const uint16_t was_sid = p->join.short_id;
	static struct remappr_clink_ops sealed;
	const uint8_t *psk;
	uint8_t first[REMAPPR_CLUSTER_PSK_LEN];
	const uint32_t t0 = k_uptime_get_32();
	int busy_again, wired, before_grace, after_grace;
	bool told;

	/* First in the suite (by name): let the uncontested election finish. */
	for (int i = 0; i < 50 && !remappr_node_bus_is_main(); i++) {
		k_sleep(K_MSEC(20));
	}
	zassert_true(remappr_node_bus_is_main(), "precondition: coordinator");
	nb_ckey_test_forget();
	nb_ckey_mint_if_none();
	zassert_true(nb_cluster_psk_get(&psk));
	memcpy(first, psk, sizeof(first));
	zassert_equal(remappr_node_bus_forget_member(0x77), -EINVAL, "no such member");

	k_sleep(K_MSEC(50));
	for (int i = 0; i < 8; i++) {
		(void)tx_has_control(REMAPPR_PKT_NONE); /* drain earlier floods */
	}
	sealed = *was_link;
	sealed.sealed = true;
	peer_forgets = 0;
	/* Port 0 as a joined child, the node_bus thread held (see above). */
	k_sched_lock();
	p->dir = NB_DOWNSTREAM;
	p->join.state = REMAPPR_JOIN_READY;
	p->join.short_id = 0x21;
	p->sid_owned[0x21 / 32U] |= BIT(0x21 % 32U);
	wired = remappr_node_bus_forget_member(0x21); /* cleartext UART: unplug first */
	p->link = &sealed;
	zassert_ok(remappr_node_bus_forget_member(0x21));
	busy_again = remappr_node_bus_forget_member(0x21);
	nb_forget_service(t0);          /* tells the member */
	nb_forget_service(t0 + 100U);   /* still in the grace */
	before_grace = peer_forgets;
	nb_forget_service(t0 + 300U);   /* drops the bond, re-keys */
	after_grace = peer_forgets;
	p->sid_owned[0x21 / 32U] &= ~BIT(0x21 % 32U);
	p->join.short_id = was_sid;
	p->link = was_link;
	p->dir = was_dir;
	k_sched_unlock();
	k_sleep(K_MSEC(20));
	told = tx_has_control(REMAPPR_PKT_CLUSTER_REMOVED);

	zassert_equal(wired, -EBUSY, "a wired member online is refused (F-a)");
	zassert_equal(busy_again, -EBUSY, "one forget at a time");
	zassert_true(told, "the member is told (F-b)");
	zassert_equal(before_grace, 0, "the bond waits out the grace");
	zassert_equal(after_grace, 1, "then the bond is dropped");
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_true(memcmp(psk, first, sizeof(first)) != 0, "and the key turned (F-d)");

	/* The peer id with no peer linked (F-g2): dropped at once by the thread. */
	memcpy(first, psk, sizeof(first));
	zassert_ok(remappr_node_bus_forget_member(REMAPPR_NODE_BUS_FORGET_PEER));
	k_sleep(K_MSEC(100));
	zassert_equal(peer_forgets, 2, "the offline peer's bond is dropped");
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_true(memcmp(psk, first, sizeof(first)) != 0, "and the key turned");
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
	nb_ckey_test_forget(); /* the next test mints afresh */
}

/* The member's side: CLUSTER_REMOVED from a sealed parent forgets the cluster
 * key; a cleartext one is ignored (F-f). */
ZTEST(node_bus_key_device, test_removed_forgets_the_key)
{
	struct nb_port *p = &nb_ports[0];
	const struct remappr_clink_ops *was_link = p->link;
	const enum nb_direction was_dir = p->dir;
	static struct remappr_clink_ops sealed;
	const uint8_t *psk;
	uint8_t stored[REMAPPR_CLUSTER_KEY_WIRE] = {0};

	nb_ckey_test_forget();
	nb_ckey_mint_if_none();
	zassert_true(nb_cluster_psk_get(&psk));
	sealed = *was_link;
	sealed.sealed = true;

	k_sched_lock();
	p->dir = NB_UPSTREAM;
	nb_forget_on_removed(p, 0U); /* cleartext: ignored */
	const bool kept = nb_cluster_psk_get(&psk);

	p->link = &sealed;
	nb_forget_on_removed(p, 1U); /* malformed: ignored */
	const bool kept_short = nb_cluster_psk_get(&psk);

	nb_forget_on_removed(p, 0U);
	p->link = was_link;
	p->dir = was_dir;
	k_sched_unlock();

	zassert_true(kept, "a cleartext parent cannot remove us");
	zassert_true(kept_short);
	zassert_false(nb_cluster_psk_get(&psk), "the key is gone");
	zassert_ok(settings_load_subtree_direct("remappr/cluster/key", ckey_stored_cb, stored));
	zassert_equal(sys_get_le32(stored), 0U, "and not stored");

	/* HIL 2026-12-21: the coordinator, still linked for its grace, handed the
	 * key straight back. Until the bond is gone the port hears nothing. */
	uint8_t pub[REMAPPR_CLUSTER_KEY_REQ_WIRE] = {9}; /* X25519 base point */

	zassert_true(p->removed, "the port is deaf");
	nb_ckey_mint_if_none(); /* something to ask for */
	p->removed_ms = k_uptime_get_32();
	inject_control(REMAPPR_PKT_CLUSTER_KEY_REQ, 7, pub, sizeof(pub));
	k_sleep(K_MSEC(50));
	zassert_false(tx_has_control(REMAPPR_PKT_CLUSTER_KEY_SEALED), "ignored while removed");
	p->removed_ms = k_uptime_get_32() - NB_REMOVED_DEAF_MS;
	inject_control(REMAPPR_PKT_CLUSTER_KEY_REQ, 7, pub, sizeof(pub));
	k_sleep(K_MSEC(50));
	zassert_true(tx_has_control(REMAPPR_PKT_CLUSTER_KEY_SEALED), "heard again afterwards");
	zassert_false(p->removed);
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
	nb_ckey_test_forget();
}
#endif /* CONFIG_REMAPPR_NODE_BUS_FORGET */

/* Named to run after the election suites, which watch the first campaign. */
ZTEST_SUITE(node_bus_key_device, NULL, nb_setup, NULL, NULL, NULL);
#endif /* CONFIG_REMAPPR_CLUSTER_KEY_DEVICE */

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_APP)
/* Device JSON v2 F7 app mode: the app writes the key into the coordinator's
 * config; the coordinator takes it (a commit turns it, epoch + 1; boot only
 * seeds) and hands it down its sealed ports. Port 0 is this suite's UART. */
#include "../../../subsys/remappr/node_bus/node_bus_internal.h"
#include <zephyr/sys/byteorder.h>

ZTEST(node_bus_key_app, test_config_key_handed_on)
{
	struct nb_port *p = &nb_ports[0];
	const struct remappr_clink_ops *was_link = p->link;
	const enum nb_direction was_dir = p->dir;
	static struct remappr_clink_ops sealed;
	uint8_t a[REMAPPR_CLUSTER_PSK_LEN], b[REMAPPR_CLUSTER_PSK_LEN];
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;
	const uint8_t *psk;
	bool sent;

	memset(a, 0xA1, sizeof(a));
	memset(b, 0xB2, sizeof(b));
	for (int i = 0; i < 50 && !remappr_node_bus_is_main(); i++) {
		k_sleep(K_MSEC(20));
	}
	zassert_true(remappr_node_bus_is_main(), "precondition: coordinator");

	/* The device never mints in app mode. */
	nb_ckey_mint_if_none();
	zassert_false(nb_ckey_held(), "no key until the app gives one");

	/* Boot seeds a keyless coordinator, epoch 1. */
	zassert_ok(remappr_node_bus_offer_cluster_key(a, false));
	k_sleep(K_MSEC(50));
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_mem_equal(psk, a, sizeof(a), "the config's key is held");

	/* A later boot with another key does not roll it (old coordinator). */
	zassert_ok(remappr_node_bus_offer_cluster_key(b, false));
	k_sleep(K_MSEC(50));
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_mem_equal(psk, a, sizeof(a), "boot does not turn a held key");

	/* A commit of the same key changes nothing; a new key turns it and goes
	 * down the sealed port with epoch 2 (thread held: no live peer here). */
	k_sleep(K_MSEC(50));
	for (int i = 0; i < 8; i++) {
		(void)tx_has_control(REMAPPR_PKT_NONE);
	}
	sealed = *was_link;
	sealed.sealed = true;
	k_sched_lock();
	p->link = &sealed;
	p->dir = NB_DOWNSTREAM;
	p->join.state = REMAPPR_JOIN_READY;
	(void)remappr_node_bus_offer_cluster_key(a, true);
	nb_ckey_service_offer();
	p->link = was_link;
	p->dir = was_dir;
	k_sched_unlock();
	k_sleep(K_MSEC(20));
	const bool same_sent = tx_has_control(REMAPPR_PKT_CLUSTER_KEY);

	k_sched_lock();
	p->link = &sealed;
	p->dir = NB_DOWNSTREAM;
	p->join.state = REMAPPR_JOIN_READY;
	(void)remappr_node_bus_offer_cluster_key(b, true);
	nb_ckey_service_offer();
	p->link = was_link;
	p->dir = was_dir;
	k_sched_unlock();
	k_sleep(K_MSEC(20));
	sent = tx_get_control(REMAPPR_PKT_CLUSTER_KEY, pl, &len);

	zassert_false(same_sent, "the same key is not a turn");
	zassert_true(sent, "the new key goes down the sealed port");
	zassert_equal(sys_get_le32(pl), 2U, "epoch + 1");
	zassert_mem_equal(&pl[4], b, sizeof(b));
	zassert_true(nb_cluster_psk_get(&psk));
	zassert_mem_equal(psk, b, sizeof(b), "and held");
	(void)remappr_node_bus_set_cluster_psk(NULL, 0);
}

ZTEST_SUITE(node_bus_key_app, NULL, nb_setup, NULL, NULL, NULL);
#endif /* CONFIG_REMAPPR_CLUSTER_KEY_APP */

/* ---- §5.8 cluster power ---------------------------------------------------- */

/* The child's claimed side, sent as a side tail when it advertises SIDE_STATUS. */
__maybe_unused static uint8_t pw_side = REMAPPR_SIDE_NONE;
__maybe_unused static uint8_t pw_side_source;

__maybe_unused static void pw_heartbeat(uint16_t src, uint8_t power)
{
	const uint8_t pl[4 + REMAPPR_NODE_HB_STATUS_TAIL_LEN + REMAPPR_NODE_HB_POWER_LEN +
			 REMAPPR_NODE_HB_SIDE_LEN] = {
		0, 0, 0, 0,  /* config hash 0 */
		0, 0, 0, 0,  /* role follower, term 0, flags 0 */
		power,
		pw_side, pw_side_source, 0, /* §5.2 side tail */
	};
	const bool side = (nb_hello_caps & REMAPPR_NODE_CAP_SIDE_STATUS) != 0U;

	inject_control(REMAPPR_PKT_HEARTBEAT, src, pl,
		       sizeof(pl) - (side ? 0U : REMAPPR_NODE_HB_SIDE_LEN));
}

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_POWER) && !IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
#if defined(CONFIG_REMAPPR_NODE_BUS_MAIN)

/* The parent: a child's input is activity, its HELD is one hold until it clears
 * or departs, and our own HEARTBEAT carries the power byte. */
ZTEST(node_bus_power_main, test_child_activity_and_held)
{
	const uint16_t child = 9;

	zassert_ok(remappr_power_svc_start());
	nb_hello_caps = REMAPPR_NODE_CAP_ROLE_STATUS | REMAPPR_NODE_CAP_POWER_LEVEL;
	drive_main_to_ready(child);

	uint8_t hb[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t hb_len = 0;

	(void)tx_has_control(REMAPPR_PKT_NONE);
	k_sleep(K_MSEC(60));
	zassert_true(tx_get_control(REMAPPR_PKT_HEARTBEAT, hb, &hb_len), "no heartbeat");
	zassert_equal(hb_len, 4U + REMAPPR_NODE_HB_STATUS_TAIL_LEN + REMAPPR_NODE_HB_POWER_LEN +
				      HB_SIDE_LEN,
		      "heartbeat carries the power byte (and the §5.2 side tail)");

	/* Keep the child alive while the clock runs down, then type on it. */
	for (int i = 0; i < 4; i++) {
		pw_heartbeat(child, 0U);
		k_sleep(K_MSEC(40));
	}
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_SLEEP, "idle main sleeps");
	inject_input(child, 0x0004, true);
	k_sleep(K_MSEC(40));
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE,
		      "a member's input wakes the coordinator");
	inject_input(child, 0x0004, false);

	pw_heartbeat(child, REMAPPR_NODE_HB_POWER_HELD);
	k_sleep(K_MSEC(40));
	zassert_true(remappr_power_svc_held(), "a child's HELD is a hold");
	pw_heartbeat(child, 0U);
	k_sleep(K_MSEC(40));
	zassert_false(remappr_power_svc_held(), "cleared with the child's byte");

	pw_heartbeat(child, REMAPPR_NODE_HB_POWER_HELD);
	k_sleep(K_MSEC(40));
	zassert_true(remappr_power_svc_held());
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + 100));
	zassert_false(remappr_node_bus_port_ready(0), "child departed");
	zassert_false(remappr_power_svc_held(), "a departed child holds nothing");
	nb_hello_caps = 0U;
}

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
/* §5.2: a child's side tail rides after its power byte; a strapped left peer
 * makes this half the right one, and the child leaving keeps that side. */
ZTEST(node_bus_power_main, test_peer_side_tail)
{
	const uint16_t child = 9;
	struct remappr_cluster_ident me;

	remappr_cluster_set_side_count(2);
	nb_hello_caps = REMAPPR_NODE_CAP_ROLE_STATUS | REMAPPR_NODE_CAP_POWER_LEVEL |
			REMAPPR_NODE_CAP_SIDE_STATUS;
	pw_side = REMAPPR_SIDE_LEFT;
	pw_side_source = REMAPPR_SIDE_SRC_STRAP;
	drive_main_to_ready(child);
	pw_heartbeat(child, 0U);
	k_sleep(K_MSEC(40));
	remappr_cluster_ident_get(&me);
	zassert_equal(me.side, REMAPPR_SIDE_RIGHT, "the complement of the child's left");
	zassert_equal(me.side_source, REMAPPR_SIDE_SRC_INFERRED);

	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + 100));
	zassert_false(remappr_node_bus_port_ready(0), "child departed");
	remappr_cluster_ident_get(&me);
	zassert_equal(me.side, REMAPPR_SIDE_RIGHT, "an inferred side stays");
	nb_hello_caps = 0U;
	pw_side = REMAPPR_SIDE_NONE;
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
/* The short-id the main gave the child that claims @p side, 0 when none. */
static uint16_t member_with_side(uint8_t side)
{
	for (uint16_t sid = 1U; sid < 64U; sid++) {
		if (remappr_cluster_member_side(sid) == side) {
			return sid;
		}
	}
	return 0U;
}

/* §5.2 (D7 part 5 finding): a joined child's re-HELLO with a new side updates
 * the coordinator's member record. */
ZTEST(node_bus_power_main, test_rehello_moves_member_side)
{
	const uint16_t child = 9;

	nb_hello_caps = REMAPPR_NODE_CAP_ROLE_STATUS | REMAPPR_NODE_CAP_POWER_LEVEL;
	nb_hello_side = REMAPPR_SIDE_RIGHT;
	drive_main_to_ready(child);

	const uint16_t sid = member_with_side(REMAPPR_SIDE_RIGHT);

	zassert_not_equal(sid, 0U, "the join recorded the child's side");
	nb_hello_side = REMAPPR_SIDE_LEFT;
	inject_hello(child); /* the child's re-HELLO after its side moved */
	k_sleep(K_MSEC(40));
	zassert_true(remappr_node_bus_port_ready(0), "a re-HELLO keeps the port READY");
	zassert_equal(remappr_cluster_member_side(sid), REMAPPR_SIDE_LEFT, "member %u side %u",
		      sid, remappr_cluster_member_side(sid));

	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + 100));
	nb_hello_caps = 0U;
	nb_hello_side = 0xFFU;
}
#endif

ZTEST_SUITE(node_bus_power_main, NULL, nb_setup, NULL, NULL, NULL);

#else /* child role */

/* Join the parent (src 0), which advertises the power byte. */
static void pw_child_ready(uint16_t my_id)
{
	nb_hello_caps = REMAPPR_NODE_CAP_ROLE_STATUS | REMAPPR_NODE_CAP_POWER_LEVEL;
	inject_hello(0);
	k_sleep(K_MSEC(60));
	(void)tx_has_control(REMAPPR_PKT_NONE); /* drain: a joined child asks for the time at once */
	uint8_t assign[4] = {(uint8_t)my_id, (uint8_t)(my_id >> 8), 1, 0};

	inject_control(REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(40));

	uint8_t reqbuf[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t reqlen = 0;
	struct remappr_sync_req sreq;

	zassert_true(tx_get_control(REMAPPR_PKT_TIME_SYNC, reqbuf, &reqlen), "no SYNC_REQ");
	zassert_equal(remappr_sync_req_decode(reqbuf, reqlen, &sreq), REMAPPR_NP_OK);

	struct remappr_sync_resp sresp = {.t1 = sreq.t1, .t2 = sreq.t1 + 50, .t3 = sreq.t1 + 60};
	uint8_t srbuf[REMAPPR_SYNC_RESP_WIRE];
	int sn = remappr_sync_resp_encode(&sresp, srbuf, sizeof(srbuf));

	inject_control(REMAPPR_PKT_TIME_SYNC, 0, srbuf, (uint16_t)sn);
	k_sleep(K_MSEC(40));
	zassert_true(remappr_node_bus_port_ready(0), "child not READY");
}

/* The follower: takes the parent's level only while asked to (even on external
 * power), sends HELD up, and runs its own clock again when told to stop. */
ZTEST(node_bus_power_node, test_follow_parent_level)
{
	zassert_ok(remappr_power_svc_start());
	pw_child_ready(4);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, "external power");

	pw_heartbeat(0, REMAPPR_POWER_SLEEP);
	k_sleep(K_MSEC(20));
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, "not following yet");

	zassert_ok(remappr_node_bus_set_power_follow(true));
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_MS * 2 + 20));
	pw_heartbeat(0, REMAPPR_POWER_SLEEP);
	k_sleep(K_MSEC(20));
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_SLEEP,
		      "a follower takes the coordinator's level");

	pw_heartbeat(0, REMAPPR_POWER_ACTIVE);
	k_sleep(K_MSEC(20));
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, "and wakes with it");

	remappr_power_svc_hold(true);
	(void)tx_has_control(REMAPPR_PKT_NONE);
	k_sleep(K_MSEC(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_MS + 10));

	uint8_t hb[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t hb_len = 0;

	zassert_true(tx_get_control(REMAPPR_PKT_HEARTBEAT, hb, &hb_len), "no heartbeat");
	zassert_true(hb[hb_len - 1U - HB_SIDE_LEN] & REMAPPR_NODE_HB_POWER_HELD, "HELD goes up");
	remappr_power_svc_hold(false);

	pw_heartbeat(0, REMAPPR_POWER_SLEEP);
	k_sleep(K_MSEC(20));
	zassert_ok(remappr_node_bus_set_power_follow(false));
	k_sleep(K_MSEC(20));
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE,
		      "own clock (external power) once it stops following");
	nb_hello_caps = 0U;
}

ZTEST_SUITE(node_bus_power_node, NULL, nb_setup, NULL, NULL, NULL);

#endif /* CONFIG_REMAPPR_NODE_BUS_MAIN */
#endif /* CONFIG_REMAPPR_CLUSTER_POWER */
