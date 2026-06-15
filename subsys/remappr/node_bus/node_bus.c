/*
 * Remappr node-bus subsystem — drives the pure node_proto wire codec over the
 * devicetree remappr,node-bus-port UARTs (architecture plan §11/§12).
 *
 * One node_bus thread services every port: it drains async-UART receive bytes
 * into a per-port COBS frame accumulator, deframes via node_proto, applies the
 * forwarding verdict (consume locally on the main / queue onward otherwise),
 * advances the join pipeline to READY, and drains each port's TX queue back out
 * over the UART. Presence is a debounced DETECT GPIO where one exists, or an
 * API-driven virtual line on transports without one (cluster simulator).
 *
 * Framing, forwarding, the join handshake and heartbeat-loss departure (rule 21
 * release synthesis) are real. The join TIME_SYNC step now runs a real §23 PTP
 * two-way exchange (child-initiated SYNC_REQ/RESP via lib/node_proto timesync);
 * config replication (§19) over the bus is still join-stubbed (M5.5b config
 * sync) — CONFIG_CHECK compares a heartbeat-advertised hash and completes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT remappr_node_bus_port

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/logging/log.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/node_election.h>
#include <remappr/node_route.h>
#include <remappr/node_timesync.h>
#include <remappr/config_sync.h>
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
#include <remappr/config_store.h>
#include <remappr/config_blob.h>
#endif

LOG_MODULE_REGISTER(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) > 0,
	     "CONFIG_REMAPPR_NODE_BUS needs at least one remappr,node-bus-port");

#define NB_PORT_COUNT     DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT)
#define NB_RX_CHUNK       64
#define NB_RX_RING_BYTES  256
#define NB_TICK_MS        10
#define NB_PRESSED_MAX    16

#define NB_IS_MAIN        IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_MAIN)
#define NB_MY_NODE_ID     ((uint16_t)CONFIG_REMAPPR_NODE_BUS_NODE_ID)

/* Static M4 topology role (election is M5). */
enum nb_direction {
	NB_DOWNSTREAM = 0, /* faces children — this node parents them (join + serve) */
	NB_UPSTREAM,       /* faces the parent / main — this node joins as a child */
};

/* Child-side join progress (the main side is modeled by struct remappr_join). */
enum nb_child_state {
	NB_CHILD_IDLE = 0,
	NB_CHILD_HELLO_SENT, /* replied to the main's HELLO */
	NB_CHILD_ASSIGNED,   /* received our short-ID */
	NB_CHILD_READY,      /* time-synced (§23) — operational */
};

/* A pressed key whose source is reachable through a port, tracked so departure
 * can synthesize releases (rule 21). */
struct nb_pressed {
	uint8_t  src;
	uint16_t input_id;
};

struct nb_port {
	/* --- devicetree-fixed --- */
	const struct device  *uart;
	struct gpio_dt_spec    detect; /* .port == NULL when absent */
	enum nb_direction      dir;
	const char            *name;
	uint16_t               assign_short_id;

	/* --- async RX --- */
	uint8_t  rx_buf[2][NB_RX_CHUNK];
	uint8_t  rx_next;
	struct ring_buf rx_rb;
	uint8_t  rx_rb_data[NB_RX_RING_BYTES];
	uint8_t  rx_acc[REMAPPR_CTRL_FRAME_MAX];
	size_t   rx_len;
	bool     rx_ovf;

	/* --- TX --- */
	struct remappr_tx_slot tx_slots[CONFIG_REMAPPR_NODE_BUS_TX_DEPTH];
	struct remappr_tx_queue txq;
	uint8_t  tx_active[REMAPPR_TX_SLOT_SIZE];
	volatile bool tx_busy;

	/* --- join / liveness --- */
	struct remappr_join        join;     /* main side */
	struct remappr_join_config join_cfg;
	enum nb_child_state        child;    /* child side */
	uint16_t  my_short_id;               /* assigned to us by the main */

	/* --- multi-hop short-ID allocation (§12): a relay defers a downstream
	 * child's join until the main grants a globally-unique short-id. --- */
	struct remappr_hello pending_hello;  /* the child's HELLO, held until granted */
	bool      awaiting_id;               /* a ROUTE_UPDATE request is outstanding */

	/* --- time-sync (§23): child measures its offset to the parent --- */
	struct remappr_timesync ts;          /* child clock-sync filter/state */
	uint32_t  sync_t1;                   /* child: outstanding SYNC_REQ tx stamp */
	bool      sync_pending;              /* child: a SYNC_REQ is awaiting its RESP */
	bool      detect_virt;               /* virtual DETECT level (no GPIO) */
	bool      detect_last;               /* debounced level last seen */
	bool      ready;
	uint32_t  last_rx_ms;
	uint32_t  last_hb_ms;

	/* --- rule-21 pressed-key tracker --- */
	struct nb_pressed pressed[NB_PRESSED_MAX];
	uint8_t  pressed_count;
};

/* Build the port table from devicetree. The "direction" enum binding orders
 * the values downstream(0), upstream(1) — DT_INST_ENUM_IDX_OR maps straight to
 * enum nb_direction. */
#define NB_PORT_INIT(inst)                                                     \
	{                                                                      \
		.uart = DEVICE_DT_GET(DT_INST_PHANDLE(inst, uart)),            \
		.detect = GPIO_DT_SPEC_INST_GET_OR(inst, detect_gpios, {0}),   \
		.dir = (enum nb_direction)DT_INST_ENUM_IDX_OR(inst, direction, \
				NB_DOWNSTREAM),                               \
		.name = DT_INST_PROP_OR(inst, label,                          \
				DT_NODE_FULL_NAME(DT_DRV_INST(inst))),        \
		.assign_short_id = (uint16_t)(inst + 1),                       \
	},

static struct nb_port nb_ports[] = {
	DT_INST_FOREACH_STATUS_OKAY(NB_PORT_INIT)
};

static remappr_node_bus_input_cb nb_sink_cb;
static void                      *nb_sink_user;
static bool                       nb_inited;
static int                        nb_upstream = -1; /* index of the upstream port */

/* §7 downstream CONTROL-verb handlers: one per verb a node applies locally, plus
 * an optional REMAPPR_PKT_NONE wildcard. Registered at init, read on delivery. */
struct nb_ctrl_handler {
	remappr_node_bus_control_cb cb;
	void    *user;
	uint8_t  type; /* verb to match, or REMAPPR_PKT_NONE for wildcard */
};
static struct nb_ctrl_handler nb_ctrl_handlers[CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS];

/* Fan a delivered (CONSUME/FLOOD) verb out to every matching handler. */
static void nb_dispatch_control(const struct remappr_ctrl_header *h,
				const uint8_t *payload)
{
	for (int i = 0; i < CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS; i++) {
		struct nb_ctrl_handler *hd = &nb_ctrl_handlers[i];

		if (hd->cb != NULL &&
		    (hd->type == REMAPPR_PKT_NONE || hd->type == h->type)) {
			hd->cb(h, payload, hd->user);
		}
	}
}

/* Cluster-wide short-ID allocator (§12). The main owns it so every node's src
 * short-ID is globally unique; relays request ids from it via ROUTE_UPDATE. The
 * src field is one byte on the wire, so ids saturate at 0xFE (254 nodes). */
static uint16_t                   nb_next_short_id = 1;

static uint16_t nb_alloc_short_id(void)
{
	uint16_t id = nb_next_short_id;

	if (nb_next_short_id < 0xFEU) {
		nb_next_short_id++;
	}
	return id;
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
/* Single per-node election FSM (§6). Driven from the node_bus thread: links up
 * when a port is present, campaigns once stable, and maps actions to flooded
 * CONTROL sends. Beacons (ROLE_ANNOUNCE) double as the liveness heartbeat. */
static struct remappr_election        nb_elect;
static struct remappr_election_config nb_elect_cfg;
static bool                           nb_elect_link_seen; /* link_up reported once */
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
/* Cluster config replication (§19). The node holds the authoritative blob in a
 * RAM-backed dual-slot store; HEARTBEAT advertises its (version, crc32). A node
 * with an older/diverged config pulls the parent's blob via CONFIG_SYNC chunks
 * and stages it. One pull at a time per node (single reassembly buffer). */
#define NB_CFG_MAX  CONFIG_REMAPPR_NODE_BUS_CONFIG_MAX_BYTES

static uint8_t nb_cfg_ram[REMAPPR_CONFIG_SLOTS][NB_CFG_MAX];
static uint8_t nb_cfg_scratch[NB_CFG_MAX];
static uint8_t nb_cfg_reasm[NB_CFG_MAX];   /* puller reassembly buffer */
static struct remappr_config_store nb_store;
static struct remappr_cfgsync_rx   nb_rx;  /* puller receiver */
static bool     nb_pulling;                /* a pull is in progress */
static uint32_t nb_cfg_version;            /* our active config version (0 = none) */
static uint32_t nb_cfg_crc;                /* our active config crc32 */

static int nb_ram_read(void *ctx, uint8_t slot, uint32_t off, void *dst,
		       size_t len)
{
	ARG_UNUSED(ctx);
	memcpy(dst, &nb_cfg_ram[slot][off], len);
	return 0;
}

static int nb_ram_erase(void *ctx, uint8_t slot)
{
	ARG_UNUSED(ctx);
	memset(nb_cfg_ram[slot], 0xFF, NB_CFG_MAX);
	return 0;
}

static int nb_ram_write(void *ctx, uint8_t slot, uint32_t off, const void *src,
			size_t len)
{
	ARG_UNUSED(ctx);
	memcpy(&nb_cfg_ram[slot][off], src, len);
	return 0;
}

static const struct remappr_flash_backend nb_cfg_be = {
	.ctx = NULL,
	.slot_size = NB_CFG_MAX,
	.read = nb_ram_read,
	.erase = nb_ram_erase,
	.write = nb_ram_write,
};

/* Refresh our advertised (version, crc) from the active blob, and seed each
 * port's join compare hash with the crc so a matching child reaches READY. */
static void nb_cfg_refresh_ident(void)
{
	const uint8_t *buf;
	size_t len;
	struct remappr_blob_header hdr;

	nb_cfg_version = 0;
	nb_cfg_crc = 0;
	if (remappr_config_store_active(&nb_store, &buf, &len) == REMAPPR_STORE_OK &&
	    remappr_blob_validate(buf, len, &hdr) == REMAPPR_CONFIG_OK) {
		nb_cfg_version = hdr.config_version;
		nb_cfg_crc = hdr.crc32;
	}
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		nb_ports[i].join_cfg.local_config_hash = nb_cfg_crc;
	}
}
#endif /* CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC */

static K_SEM_DEFINE(nb_wake, 0, 1);
static K_THREAD_STACK_DEFINE(nb_stack, CONFIG_REMAPPR_NODE_BUS_THREAD_STACK_SIZE);
static struct k_thread nb_thread;

/* ---- small helpers ------------------------------------------------------- */

static inline uint32_t nb_now(void)
{
	return k_uptime_get_32();
}

/* Free-running ~1 MHz (microsecond) timestamp for the PTP exchange (§23 — the
 * sync clock is the HF cycle counter, never the millisecond uptime). Wrap-safe
 * u32; on STM32 a dedicated 1 MHz timer/sync-pin replaces this (M4-on-hardware). */
static inline uint32_t nb_ts_now(void)
{
	return k_cyc_to_us_near32(k_cycle_get_32());
}

/* The runtime input-consuming role: the live election outcome when election is
 * enabled, else the static Kconfig pin. */
static inline bool nb_role_is_main(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	return (remappr_election_role(&nb_elect) & REMAPPR_ROLE_CLUSTER_MAIN) != 0;
#else
	return NB_IS_MAIN;
#endif
}

static void nb_deliver(const struct remappr_input_event *ev)
{
	if (nb_sink_cb != NULL) {
		nb_sink_cb(ev, nb_sink_user);
	}
}

static void nb_track_press(struct nb_port *p, const struct remappr_input_event *ev)
{
	if (ev->pressed) {
		for (uint8_t i = 0; i < p->pressed_count; i++) {
			if (p->pressed[i].src == ev->src &&
			    p->pressed[i].input_id == ev->input_id) {
				return; /* already down */
			}
		}
		if (p->pressed_count < NB_PRESSED_MAX) {
			p->pressed[p->pressed_count].src = ev->src;
			p->pressed[p->pressed_count].input_id = ev->input_id;
			p->pressed_count++;
		}
	} else {
		for (uint8_t i = 0; i < p->pressed_count; i++) {
			if (p->pressed[i].src == ev->src &&
			    p->pressed[i].input_id == ev->input_id) {
				p->pressed[i] = p->pressed[--p->pressed_count];
				return;
			}
		}
	}
}

/* Emit a release for every key still down through this port, then forget them
 * (rule 21: a departed subtree leaves no stuck keys). */
static void nb_synthesize_releases(struct nb_port *p)
{
	for (uint8_t i = 0; i < p->pressed_count; i++) {
		struct remappr_input_event rel = {
			.kind = REMAPPR_INPUT_KEY,
			.pressed = false,
			.src = p->pressed[i].src,
			.input_id = p->pressed[i].input_id,
		};
		nb_deliver(&rel);
	}
	p->pressed_count = 0;
}

/* ---- TX path ------------------------------------------------------------- */

static void nb_kick_tx(struct nb_port *p)
{
	int n;

	if (p->tx_busy || remappr_tx_queue_count(&p->txq) == 0) {
		return;
	}
	n = remappr_tx_queue_pop(&p->txq, p->tx_active, sizeof(p->tx_active), NULL);
	if (n <= 0) {
		return;
	}
	p->tx_busy = true;
	if (uart_tx(p->uart, p->tx_active, (size_t)n, SYS_FOREVER_US) != 0) {
		p->tx_busy = false; /* driver refused — retry next tick */
	}
}

static void nb_enqueue(struct nb_port *p, const uint8_t *frame, uint16_t len,
		       enum remappr_tx_class cls)
{
	int rc = remappr_tx_queue_push(&p->txq, frame, len, cls);

	if (rc == REMAPPR_NP_EFULL) {
		LOG_WRN("%s: CONTROL TX back-pressure (queue full)", p->name);
	} else if (rc != REMAPPR_NP_OK) {
		LOG_WRN("%s: TX enqueue failed (%d)", p->name, rc);
	}
	k_sem_give(&nb_wake);
}

static void nb_send_control(struct nb_port *p, uint8_t type, uint16_t dst,
			    const uint8_t *payload, uint16_t len)
{
	struct remappr_ctrl_header h = {
		.len = len,
		.type = type,
		.flags = 0,
		.src = NB_MY_NODE_ID,
		.dst = dst,
		.seq = 0,
		.hop_limit = 8,
		.timestamp = nb_now() * 1000U,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int n = remappr_ctrl_frame(&h, payload, frame, sizeof(frame));

	if (n > 0) {
		nb_enqueue(p, frame, (uint16_t)n, REMAPPR_TX_CONTROL);
	} else {
		LOG_ERR("%s: control frame build failed (%d)", p->name, n);
	}
}

static void nb_send_hello(struct nb_port *p)
{
	const uint8_t uid[4] = {
		(uint8_t)(NB_MY_NODE_ID & 0xFF), (uint8_t)(NB_MY_NODE_ID >> 8),
		0xAA, 0x55,
	};
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		.caps = 0,
		.port_count = NB_PORT_COUNT,
		.max_baud = 1000000,
		.uid_len = sizeof(uid),
	};
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD];
	int n;

	memcpy(hello.uid, uid, sizeof(uid));
	n = remappr_hello_encode(&hello, payload, sizeof(payload));
	if (n > 0) {
		nb_send_control(p, REMAPPR_PKT_HELLO, REMAPPR_CTRL_BROADCAST,
				payload, (uint16_t)n);
	}
}

static void nb_send_heartbeat(struct nb_port *p)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	/* Advertise our active config identity (§19): version then crc32 (LE). */
	uint8_t payload[8] = {
		(uint8_t)nb_cfg_version, (uint8_t)(nb_cfg_version >> 8),
		(uint8_t)(nb_cfg_version >> 16), (uint8_t)(nb_cfg_version >> 24),
		(uint8_t)nb_cfg_crc, (uint8_t)(nb_cfg_crc >> 8),
		(uint8_t)(nb_cfg_crc >> 16), (uint8_t)(nb_cfg_crc >> 24),
	};
#else
	uint32_t hash = p->join_cfg.local_config_hash;
	uint8_t payload[4] = {
		(uint8_t)hash, (uint8_t)(hash >> 8),
		(uint8_t)(hash >> 16), (uint8_t)(hash >> 24),
	};
#endif

	nb_send_control(p, REMAPPR_PKT_HEARTBEAT, REMAPPR_CTRL_BROADCAST,
			payload, sizeof(payload));
}

/* ---- time-sync exchange (§23) -------------------------------------------- *
 * Child-initiated, disambiguated by payload length: a 4-byte TIME_SYNC is a
 * SYNC_REQ, a 16-byte one is a SYNC_RESP. The child stamps t1 and sends a REQ;
 * the parent stamps t2 (rx) and t3 (tx) and answers with a RESP echoing t1 and
 * carrying its own offset-to-root; the child stamps t4 and folds the sample. */

static void nb_send_sync_req(struct nb_port *p)
{
	struct remappr_sync_req req = {.t1 = nb_ts_now()};
	uint8_t payload[REMAPPR_SYNC_REQ_WIRE];
	int n = remappr_sync_req_encode(&req, payload, sizeof(payload));

	if (n > 0) {
		p->sync_t1 = req.t1;
		p->sync_pending = true;
		nb_send_control(p, REMAPPR_PKT_TIME_SYNC, NB_MY_NODE_ID,
				payload, (uint16_t)n);
	}
}

static void nb_send_sync_resp(struct nb_port *p, uint32_t t1, uint32_t t2)
{
	struct remappr_sync_resp resp = {
		.t1 = t1,
		.t2 = t2,
		.t3 = nb_ts_now(),
		/* Forward OUR offset to the clock root so the child chains to it
		 * (§23): a relay advertises its upstream root_offset; the main's
		 * upstream is unsynced (0), making it the root. Not p->ts — that is
		 * the child-facing port and is never synced as a child. */
		.parent_root_offset = nb_upstream >= 0
			? nb_ports[nb_upstream].ts.root_offset : 0,
	};
	uint8_t payload[REMAPPR_SYNC_RESP_WIRE];
	int n = remappr_sync_resp_encode(&resp, payload, sizeof(payload));

	if (n > 0) {
		nb_send_control(p, REMAPPR_PKT_TIME_SYNC, p->join.short_id,
				payload, (uint16_t)n);
	}
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
/* ---- config replication exchange (§19) ----------------------------------- *
 * CONFIG_SYNC is disambiguated by payload length: a 10-byte payload is a REQ
 * (puller->source), an 18+-byte payload a CHUNK (source->puller). The puller
 * requests offset == received() until the blob is whole, validates + stages it
 * into the dual-slot store, then advertises the new (version, crc) so its
 * parent's join FSM converges to READY. */

static void nb_cfg_send_req(struct nb_port *p, uint32_t version)
{
	struct remappr_cfgsync_req req = {
		.version = version,
		.offset = remappr_cfgsync_rx_received(&nb_rx),
		.max_len = REMAPPR_CFGSYNC_CHUNK_MAX_DATA,
	};
	uint8_t payload[REMAPPR_CFGSYNC_REQ_WIRE];
	int n = remappr_cfgsync_req_encode(&req, payload, sizeof(payload));

	if (n > 0) {
		nb_send_control(p, REMAPPR_PKT_CONFIG_SYNC, NB_MY_NODE_ID,
				payload, (uint16_t)n);
	}
}

/* Source side: answer a puller's REQ with one CHUNK of our active blob. */
static void nb_cfg_serve_req(struct nb_port *p, const uint8_t *payload,
			     uint16_t len)
{
	struct remappr_cfgsync_req req;
	const uint8_t *blob;
	size_t blob_len;
	uint32_t avail;
	struct remappr_cfgsync_chunk chunk;
	uint8_t out[REMAPPR_CTRL_MAX_PAYLOAD];
	int n;

	if (remappr_cfgsync_req_decode(payload, len, &req) != REMAPPR_NP_OK) {
		return;
	}
	if (remappr_config_store_active(&nb_store, &blob, &blob_len) !=
	    REMAPPR_STORE_OK) {
		return; /* nothing to serve */
	}
	if (req.offset >= blob_len) {
		return; /* puller already has the whole blob */
	}
	avail = (uint32_t)blob_len - req.offset;
	chunk.version = nb_cfg_version;
	chunk.offset = req.offset;
	chunk.total_len = (uint32_t)blob_len;
	chunk.blob_crc = nb_cfg_crc;
	chunk.len = (uint16_t)MIN(avail, (uint32_t)MIN(req.max_len,
				  REMAPPR_CFGSYNC_CHUNK_MAX_DATA));
	chunk.data = blob + req.offset;

	n = remappr_cfgsync_chunk_encode(&chunk, out, sizeof(out));
	if (n > 0) {
		nb_send_control(p, REMAPPR_PKT_CONFIG_SYNC, p->join.short_id,
				out, (uint16_t)n);
	}
}

/* Puller side: a HEARTBEAT advertised the parent's config — pull if we are
 * behind. Idempotent while a pull is already running. */
static void nb_cfg_on_parent_ident(struct nb_port *p, uint32_t version,
				   uint32_t crc)
{
	enum remappr_cfgsync_verdict v =
		remappr_cfgsync_compare(nb_cfg_version, nb_cfg_crc, version, crc);

	if (v == REMAPPR_CFGSYNC_CURRENT || nb_pulling) {
		return;
	}
	nb_pulling = true;
	remappr_cfgsync_rx_init(&nb_rx, nb_cfg_reasm, NB_CFG_MAX);
	LOG_INF("%s: config stale (have v%u, parent v%u) — pulling", p->name,
		nb_cfg_version, version);
	nb_cfg_send_req(p, version);
}

/* Puller side: a CHUNK arrived. Feed it; on completion validate + stage into
 * the dual-slot store and adopt the new identity, else re-request the gap. */
static void nb_cfg_on_chunk(struct nb_port *p, const uint8_t *payload,
			    uint16_t len)
{
	struct remappr_cfgsync_chunk chunk;
	int r;

	if (!nb_pulling ||
	    remappr_cfgsync_chunk_decode(payload, len, &chunk) != REMAPPR_NP_OK) {
		return;
	}
	r = remappr_cfgsync_rx_feed(&nb_rx, &chunk);
	switch (r) {
	case REMAPPR_CFGSYNC_RX_OK:
	case REMAPPR_CFGSYNC_RX_DUP:
	case REMAPPR_CFGSYNC_RX_GAP:
		nb_cfg_send_req(p, chunk.version); /* request received()..  */
		break;
	case REMAPPR_CFGSYNC_RX_DONE: {
		uint32_t total = remappr_cfgsync_rx_received(&nb_rx);
		int rc = remappr_config_store_stage_begin(&nb_store);

		nb_pulling = false;
		if (rc == REMAPPR_STORE_OK) {
			rc = remappr_config_store_stage_write(&nb_store,
							      nb_cfg_reasm, total);
		}
		if (rc == REMAPPR_STORE_OK) {
			rc = remappr_config_store_commit(&nb_store);
		}
		if (rc == REMAPPR_STORE_OK) {
			nb_cfg_refresh_ident();
			LOG_INF("%s: config updated -> v%u crc 0x%08x", p->name,
				nb_cfg_version, nb_cfg_crc);
		} else {
			(void)remappr_config_store_rollback(&nb_store);
			LOG_WRN("%s: config stage failed (%d) — keeping current",
				p->name, rc);
		}
		break;
	}
	default: /* RX_EINVAL / RX_ENOSPC */
		nb_pulling = false;
		LOG_WRN("%s: config reassembly error (%d)", p->name, r);
		break;
	}
}
#endif /* CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
/* ---- election control-plane (§6) ----------------------------------------- */

/* Flood a CONTROL payload out every port (the FSM's broadcast primitive). */
static void nb_flood_control(uint8_t type, const uint8_t *payload, uint16_t len)
{
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		nb_send_control(&nb_ports[i], type, REMAPPR_CTRL_BROADCAST,
				payload, len);
	}
}

static void nb_send_offer(void)
{
	struct remappr_election_offer o = {
		.epoch = remappr_election_epoch(&nb_elect),
		.score = nb_elect_cfg.self,
	};
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_election_offer_encode(&o, payload, sizeof(payload));

	if (n > 0) {
		nb_flood_control(REMAPPR_PKT_ELECTION_OFFER, payload, (uint16_t)n);
	}
}

/* A BEACON (ROLE_ANNOUNCE) announces the main and serves as the liveness
 * heartbeat; satellites refresh their failover timer on each one. */
static void nb_send_beacon(void)
{
	struct remappr_beacon b = {
		.epoch = remappr_election_epoch(&nb_elect),
		.root = NB_MY_NODE_ID,
		.depth = 0,
	};
	uint8_t payload[REMAPPR_BEACON_WIRE];
	int n = remappr_beacon_encode(&b, payload, sizeof(payload));

	if (n > 0) {
		nb_flood_control(REMAPPR_PKT_ROLE_ANNOUNCE, payload, (uint16_t)n);
	}
}

static void nb_send_handover(void)
{
	/* M5.5a carries an empty behavior snapshot; the engine fills active
	 * layers / pending decisions / pressed-key set in M6. The mandatory
	 * all-keys-up is emitted separately via HID_RELEASE_ALL below. */
	struct remappr_main_handover h = {
		.epoch = remappr_election_epoch(&nb_elect),
	};
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_main_handover_encode(&h, payload, sizeof(payload));

	if (n > 0) {
		nb_flood_control(REMAPPR_PKT_MAIN_HANDOVER, payload, (uint16_t)n);
	}
}

/* Release every key still held through every port, to the local host (rule 21:
 * a demoting/failing main must never leave the host with stuck keys). */
static void nb_release_all_ports(void)
{
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		nb_synthesize_releases(&nb_ports[i]);
	}
}

static void nb_run_elect_actions(uint32_t act, uint32_t now)
{
	ARG_UNUSED(now);

	if (act == REMAPPR_ELECT_ACT_NONE) {
		return;
	}
	if (act & REMAPPR_ELECT_ACT_BROADCAST_OFFER) {
		nb_send_offer();
	}
	if (act & REMAPPR_ELECT_ACT_BECOME_MAIN) {
		LOG_INF("ELECTED MAIN epoch=%u node=%u",
			remappr_election_epoch(&nb_elect), NB_MY_NODE_ID);
	}
	/* FLOOD_BEACON and SEND_HEARTBEAT both map to one beacon flood. */
	if (act & (REMAPPR_ELECT_ACT_FLOOD_BEACON |
		   REMAPPR_ELECT_ACT_SEND_HEARTBEAT)) {
		nb_send_beacon();
	}
	if (act & REMAPPR_ELECT_ACT_SEND_HANDOVER) {
		nb_send_handover();
	}
	if (act & (REMAPPR_ELECT_ACT_HID_RELEASE_ALL |
		   REMAPPR_ELECT_ACT_SYNTHESIZE_RELEASES)) {
		nb_release_all_ports();
	}
	if (act & REMAPPR_ELECT_ACT_BECOME_SATELLITE) {
		LOG_INF("SATELLITE epoch=%u node=%u",
			remappr_election_epoch(&nb_elect), NB_MY_NODE_ID);
	}
}

/* Drive the FSM from a received election CONTROL packet. The packet still falls
 * through to the normal flood path so beacons/offers propagate hop-by-hop. */
static void nb_handle_election(struct remappr_ctrl_header *h,
			       const uint8_t *payload, uint32_t now)
{
	switch (h->type) {
	case REMAPPR_PKT_ELECTION_OFFER: {
		struct remappr_election_offer o;

		if (remappr_election_offer_decode(payload, h->len, &o) ==
		    REMAPPR_NP_OK) {
			nb_run_elect_actions(
				remappr_election_rx_offer(&nb_elect, &o, now), now);
		}
		break;
	}
	case REMAPPR_PKT_ROLE_ANNOUNCE: {
		struct remappr_beacon b;

		if (remappr_beacon_decode(payload, h->len, &b) == REMAPPR_NP_OK) {
			nb_run_elect_actions(
				remappr_election_rx_beacon(&nb_elect, &b, now), now);
		}
		break;
	}
	case REMAPPR_PKT_MAIN_HANDOVER: {
		struct remappr_main_handover ho;

		if (remappr_main_handover_decode(payload, h->len, &ho) ==
		    REMAPPR_NP_OK) {
			/* Successor reseed: accept + log; behavior-state apply (active
			 * layers / pending decisions / pressed set) is M6. */
			LOG_INF("rx MAIN_HANDOVER epoch=%u layers=0x%08x pressed=%u",
				ho.epoch, ho.active_layers, ho.pressed_count);
		}
		break;
	}
	default:
		break;
	}
}
#endif /* CONFIG_REMAPPR_NODE_BUS_ELECTION */

/* ---- join FSM action dispatch (main side) -------------------------------- */

static void nb_run_actions(struct nb_port *p, uint32_t actions, uint32_t now);

static void nb_send_assign(struct nb_port *p)
{
	/* Tell the child its short-ID + the negotiated version. */
	uint8_t payload[4] = {
		(uint8_t)p->join.short_id, (uint8_t)(p->join.short_id >> 8),
		(uint8_t)p->join.negotiated_ver,
		(uint8_t)(p->join.negotiated_ver >> 8),
	};

	nb_send_control(p, REMAPPR_PKT_NODE_INFO, p->join.short_id,
			payload, sizeof(payload));
}

static void nb_run_actions(struct nb_port *p, uint32_t actions, uint32_t now)
{
	if (actions & REMAPPR_JOIN_ACT_OPEN_AND_HELLO) {
		nb_send_hello(p);
	}
	if (actions & REMAPPR_JOIN_ACT_ASSIGN_SHORT_ID) {
		nb_send_assign(p);
	}
	if (actions & REMAPPR_JOIN_ACT_START_TIME_SYNC) {
		/* §23: the child drives the PTP exchange once it is assigned, so
		 * the main only has to answer its SYNC_REQ (see nb_handle_control).
		 * Advancing the main's join FSM happens when it sends the RESP. */
		LOG_DBG("%s: awaiting child SYNC_REQ", p->name);
	}
	if (actions & REMAPPR_JOIN_ACT_REQUEST_CONFIG_SYNC) {
		/* M4 stub: config replication (§19) is M5 — treat the pull as
		 * instantly complete so the FSM reaches READY. */
		LOG_DBG("%s: config-sync stub -> immediate", p->name);
		nb_run_actions(p, remappr_join_config_synced(&p->join, now), now);
	}
	if (actions & REMAPPR_JOIN_ACT_MARK_READY) {
		p->ready = true;
		p->last_rx_ms = now;
		LOG_INF("%s: READY (short-id %u, ver %u)", p->name,
			p->join.short_id, p->join.negotiated_ver);
	}
	if (actions & REMAPPR_JOIN_ACT_SYNTHESIZE_RELEASES) {
		nb_synthesize_releases(p);
	}
	if (actions & REMAPPR_JOIN_ACT_SWAP_AND_RETRY) {
		/* No pin crossover on emul/native-pty; resend HELLO. On STM32
		 * this also toggles the USART SWAP bit (M4-on-hardware). */
		LOG_DBG("%s: crossover retry", p->name);
		nb_send_hello(p);
	}
	if (actions & REMAPPR_JOIN_ACT_GO_INCOMPATIBLE) {
		LOG_ERR("%s: incompatible protocol version — port idle (§36)",
			p->name);
		p->ready = false;
	}
}

/* ---- received-packet handling -------------------------------------------- */

static void nb_handle_input(struct nb_port *p, const struct remappr_input_event *ev)
{
	enum remappr_fwd fwd = remappr_forward_input(nb_role_is_main());

	if (fwd == REMAPPR_FWD_CONSUME) {
		nb_track_press(p, ev);
		nb_deliver(ev);
	} else if (fwd == REMAPPR_FWD_FORWARD && nb_upstream >= 0) {
		uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
		int n = remappr_input_event_frame(ev, frame, sizeof(frame));

		if (n > 0) {
			nb_enqueue(&nb_ports[nb_upstream], frame, (uint16_t)n,
				   REMAPPR_TX_INPUT);
		}
	}
}

/* ---- multi-hop short-ID allocation (§12) --------------------------------- */

/* Send a ROUTE_UPDATE on @p out. dst is unused (routing is explicit in
 * nb_handle_route), so it is broadcast. */
static void nb_send_route(struct nb_port *out, const struct remappr_route_update *r)
{
	uint8_t payload[REMAPPR_ROUTE_WIRE_MAX];
	int n = remappr_route_encode(r, payload, sizeof(payload));

	if (n > 0) {
		nb_send_control(out, REMAPPR_PKT_ROUTE_UPDATE, REMAPPR_CTRL_BROADCAST,
				payload, (uint16_t)n);
	}
}

/* A relay defers a downstream child's join until the main grants a short-id:
 * stash the HELLO and ask upstream. @p p is the child-facing downstream port;
 * the request's nonce is that port's index so the grant can be matched back. */
static void nb_route_request_id(struct nb_port *p, const struct remappr_hello *hello)
{
	if (p->awaiting_id || nb_upstream < 0) {
		return; /* already pending, or no parent to ask */
	}
	p->pending_hello = *hello;
	p->awaiting_id = true;

	struct remappr_route_update req = {
		.kind = REMAPPR_ROUTE_REQUEST,
		.origin_node_id = NB_MY_NODE_ID,
		.nonce = (uint8_t)(p - nb_ports),
	};
	LOG_INF("%s: requesting short-id for child (nonce %u)", p->name, req.nonce);
	nb_send_route(&nb_ports[nb_upstream], &req);
}

/* Handle a ROUTE_UPDATE (runs regardless of port direction; consumes the frame).
 * REQUEST flows up to the main, which allocates and floods a GRANT back down;
 * the requesting relay matches the grant by origin + nonce and resumes the join. */
static void nb_handle_route(struct nb_port *p, const uint8_t *payload,
			    uint16_t len, uint32_t now)
{
	struct remappr_route_update r;

	if (remappr_route_decode(payload, len, &r) != REMAPPR_NP_OK) {
		return;
	}

	if (r.kind == REMAPPR_ROUTE_REQUEST) {
		if (nb_role_is_main()) {
			struct remappr_route_update g = {
				.kind = REMAPPR_ROUTE_GRANT,
				.origin_node_id = r.origin_node_id,
				.nonce = r.nonce,
				.short_id = nb_alloc_short_id(),
			};
			LOG_INF("main: granting short-id %u to node %u (nonce %u)",
				g.short_id, g.origin_node_id, g.nonce);
			for (int i = 0; i < NB_PORT_COUNT; i++) {
				if (nb_ports[i].dir == NB_DOWNSTREAM) {
					nb_send_route(&nb_ports[i], &g);
				}
			}
		} else if (nb_upstream >= 0) {
			nb_send_route(&nb_ports[nb_upstream], &r); /* relay up */
		}
		return;
	}

	/* GRANT. */
	if (r.origin_node_id == NB_MY_NODE_ID) {
		if (r.nonce < NB_PORT_COUNT) {
			struct nb_port *cp = &nb_ports[r.nonce];

			if (cp->awaiting_id) {
				cp->join_cfg.assign_short_id = r.short_id;
				cp->awaiting_id = false;
				nb_run_actions(cp, remappr_join_hello(&cp->join,
						&cp->pending_hello, now), now);
			}
		}
		return;
	}

	/* Not ours — flood it on, away from the ingress port. */
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (&nb_ports[i] != p) {
			nb_send_route(&nb_ports[i], &r);
		}
	}
}

static void nb_handle_control(struct nb_port *p, struct remappr_ctrl_header *h,
			      const uint8_t *payload, uint32_t now)
{
	LOG_DBG("%s: rx CONTROL type=0x%02x len=%u src=%u state=%d", p->name,
		h->type, h->len, h->src, p->join.state);

	if (h->type == REMAPPR_PKT_ROUTE_UPDATE) {
		nb_handle_route(p, payload, h->len, now);
		return;
	}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	/* Drive the election FSM on election packets, then let them flood on
	 * (handled below) so beacons/offers reach the rest of the tree. */
	if (h->type == REMAPPR_PKT_ELECTION_OFFER ||
	    h->type == REMAPPR_PKT_ROLE_ANNOUNCE ||
	    h->type == REMAPPR_PKT_MAIN_HANDOVER) {
		nb_handle_election(h, payload, now);
	}
#endif

	/* Role is per-PORT, not per-node: a downstream port faces children, so it
	 * runs the parent side of the join (assign short-id, serve time-sync +
	 * config); an upstream port faces the parent, so it runs the child side.
	 * The cluster main has no live upstream; a relay runs both — parent on its
	 * downstream link, child on its upstream link (multi-hop join, §12). */
	if (p->dir == NB_DOWNSTREAM) {
		switch (h->type) {
		case REMAPPR_PKT_HELLO: {
			struct remappr_hello remote;

			if (remappr_hello_decode(payload, h->len, &remote) !=
			    REMAPPR_NP_OK) {
				return;
			}
			/* Short-IDs are minted by the main so they are globally
			 * unique (§12). The main allocates one now; a relay defers
			 * the join and asks the main for an id first. */
			if (nb_role_is_main()) {
				p->join_cfg.assign_short_id = nb_alloc_short_id();
				nb_run_actions(p, remappr_join_hello(&p->join,
						&remote, now), now);
			} else {
				nb_route_request_id(p, &remote);
			}
			return;
		}
		case REMAPPR_PKT_TIME_SYNC: {
			/* §23: answer the child's SYNC_REQ with a stamped SYNC_RESP.
			 * t2 is the receive stamp; t3 is taken inside nb_send_sync_resp
			 * just before transmit. Sending the RESP completes our part of
			 * the exchange, so advance the join FSM. */
			struct remappr_sync_req req;

			if (h->len != REMAPPR_SYNC_REQ_WIRE ||
			    remappr_sync_req_decode(payload, h->len, &req) !=
			    REMAPPR_NP_OK) {
				return; /* not a REQ (e.g. a stray RESP) — ignore */
			}
			nb_send_sync_resp(p, req.t1, nb_ts_now());
			nb_run_actions(p, remappr_join_time_synced(&p->join, now),
				       now);
			return;
		}
		case REMAPPR_PKT_HEARTBEAT:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
			/* §19: the child advertises its config (version, crc32). Its
			 * crc is the join compare key. While the child is pulling
			 * (state CONFIG_SYNC) a matching crc means it has caught up. */
			if (h->len >= 8) {
				uint32_t child_crc = (uint32_t)payload[4] |
						     ((uint32_t)payload[5] << 8) |
						     ((uint32_t)payload[6] << 16) |
						     ((uint32_t)payload[7] << 24);

				if (p->join.state == REMAPPR_JOIN_CONFIG_CHECK) {
					nb_run_actions(p, remappr_join_config_hash(
						&p->join, child_crc, now), now);
				} else if (p->join.state == REMAPPR_JOIN_CONFIG_SYNC &&
					   child_crc == nb_cfg_crc) {
					nb_run_actions(p, remappr_join_config_synced(
						&p->join, now), now);
				}
			}
#else
			if (p->join.state == REMAPPR_JOIN_CONFIG_CHECK &&
			    h->len >= 4) {
				uint32_t hash = (uint32_t)payload[0] |
						((uint32_t)payload[1] << 8) |
						((uint32_t)payload[2] << 16) |
						((uint32_t)payload[3] << 24);
				nb_run_actions(p, remappr_join_config_hash(
						&p->join, hash, now), now);
			}
#endif
			return;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
		case REMAPPR_PKT_CONFIG_SYNC:
			/* Source side: answer a child's pull REQ (10-byte payload). */
			if (h->len == REMAPPR_CFGSYNC_REQ_WIRE) {
				nb_cfg_serve_req(p, payload, h->len);
			}
			return;
#endif
		default:
			break;
		}
	} else { /* child side */
		switch (h->type) {
		case REMAPPR_PKT_HELLO: {
			struct remappr_hello remote;

			if (remappr_hello_decode(payload, h->len, &remote) !=
			    REMAPPR_NP_OK) {
				return;
			}
			if (remappr_proto_negotiate(REMAPPR_NODE_PROTO_VERSION,
						    REMAPPR_NODE_PROTO_VERSION,
						    remote.proto_min,
						    remote.proto_max) < 0) {
				LOG_ERR("%s: no common version with main (§36)",
					p->name);
				return;
			}
			nb_send_hello(p); /* reply with ours */
			p->child = NB_CHILD_HELLO_SENT;
			return;
		}
		case REMAPPR_PKT_NODE_INFO:
			if (h->len >= 2) {
				p->my_short_id = (uint16_t)payload[0] |
						 ((uint16_t)payload[1] << 8);
				p->child = NB_CHILD_ASSIGNED;
				LOG_INF("%s: assigned short-id %u", p->name,
					p->my_short_id);
				/* §23: kick off the two-way time-sync exchange. */
				nb_send_sync_req(p);
			}
			return;
		case REMAPPR_PKT_TIME_SYNC: {
			/* §23: a SYNC_RESP for our outstanding SYNC_REQ. Stamp t4,
			 * fold the offset/delay sample, and chain to the parent's
			 * root offset. Completing this marks us operational. */
			struct remappr_sync_resp resp;
			struct remappr_sync_sample sample;
			uint32_t t4 = nb_ts_now();

			if (h->len != REMAPPR_SYNC_RESP_WIRE || !p->sync_pending ||
			    remappr_sync_resp_decode(payload, h->len, &resp) !=
			    REMAPPR_NP_OK || resp.t1 != p->sync_t1) {
				return; /* not our RESP — ignore (stale/duplicate) */
			}
			p->sync_pending = false;
			if (remappr_timesync_compute(resp.t1, resp.t2, resp.t3, t4,
						     &sample) == REMAPPR_NP_OK) {
				remappr_timesync_update(&p->ts, &sample,
							resp.parent_root_offset);
			}
			if (p->child >= NB_CHILD_ASSIGNED) {
				p->child = NB_CHILD_READY;
				p->ready = true;
				LOG_INF("%s: child READY (offset %d us, root %d us)",
					p->name, p->ts.offset_to_parent,
					p->ts.root_offset);
			}
			return;
		}
		case REMAPPR_PKT_HEARTBEAT:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
			/* §19: the parent advertises its config (version, crc32). If
			 * we are behind, pull it. */
			if (h->len >= 8 && p->child >= NB_CHILD_ASSIGNED) {
				uint32_t pv = (uint32_t)payload[0] |
					      ((uint32_t)payload[1] << 8) |
					      ((uint32_t)payload[2] << 16) |
					      ((uint32_t)payload[3] << 24);
				uint32_t pc = (uint32_t)payload[4] |
					      ((uint32_t)payload[5] << 8) |
					      ((uint32_t)payload[6] << 16) |
					      ((uint32_t)payload[7] << 24);

				nb_cfg_on_parent_ident(p, pv, pc);
			}
#endif
			return; /* liveness only — last_rx already refreshed */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
		case REMAPPR_PKT_CONFIG_SYNC:
			/* Puller side: a CHUNK (18+-byte payload) of the parent's blob. */
			if (h->len >= REMAPPR_CFGSYNC_CHUNK_WIRE_MIN) {
				nb_cfg_on_chunk(p, payload, h->len);
			}
			return;
#endif
		default:
			break;
		}
	}

	/* Not consumed above: apply the generic forwarding verdict (§11). */
	enum remappr_fwd fwd = remappr_forward_control(h, NB_MY_NODE_ID);

	/* §7 downstream plane: a verb addressed to us (CONSUME) or broadcast
	 * (FLOOD) is applied locally via the control sink. A FLOOD still floods on
	 * below so the rest of the subtree applies it too. */
	if (fwd == REMAPPR_FWD_CONSUME || fwd == REMAPPR_FWD_FLOOD) {
		nb_dispatch_control(h, h->len ? payload : NULL);
	}

	if (fwd == REMAPPR_FWD_FORWARD || fwd == REMAPPR_FWD_FLOOD) {
		uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
		int n = remappr_ctrl_frame(h, h->len ? payload : NULL,
					   frame, sizeof(frame));

		if (n > 0) {
			for (int i = 0; i < NB_PORT_COUNT; i++) {
				struct nb_port *q = &nb_ports[i];

				if (q == p) {
					continue; /* never echo to ingress */
				}
				if (fwd == REMAPPR_FWD_FORWARD &&
				    q->dir != NB_UPSTREAM) {
					continue; /* unicast: toward parent */
				}
				nb_enqueue(q, frame, (uint16_t)n,
					   REMAPPR_TX_CONTROL);
			}
		}
	}
}

static void nb_process_frame(struct nb_port *p, const uint8_t *frame, size_t len,
			     uint32_t now)
{
	uint8_t dec[REMAPPR_CTRL_RECORD_MAX];
	int dl = remappr_cobs_decode(frame, len, dec, sizeof(dec));

	if (dl < 0) {
		LOG_DBG("%s: bad COBS frame (%d)", p->name, dl);
		return;
	}

	p->last_rx_ms = now;

	if (dl == REMAPPR_INPUT_EVENT_LEN + 1) {
		/* Fast path: already decoded — verify CRC-8 and decode in place. */
		struct remappr_input_event ev;

		if (remappr_crc8_ccitt(dec, REMAPPR_INPUT_EVENT_LEN) !=
		    dec[REMAPPR_INPUT_EVENT_LEN]) {
			LOG_DBG("%s: input CRC fail", p->name);
			return;
		}
		if (remappr_input_event_decode(dec, &ev) == REMAPPR_NP_OK) {
			nb_handle_input(p, &ev);
		}
	} else {
		struct remappr_ctrl_header h;
		const uint8_t *payload;
		uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];

		if (remappr_ctrl_deframe(frame, len, scratch, sizeof(scratch),
					 &h, &payload) == REMAPPR_NP_OK) {
			nb_handle_control(p, &h, payload, now);
		} else {
			LOG_DBG("%s: control deframe fail", p->name);
		}
	}
}

static void nb_drain_rx(struct nb_port *p, uint32_t now)
{
	uint8_t b;

	while (ring_buf_get(&p->rx_rb, &b, 1) == 1) {
		if (b == REMAPPR_FRAME_DELIMITER) {
			if (p->rx_len > 0 && !p->rx_ovf) {
				nb_process_frame(p, p->rx_acc, p->rx_len, now);
			}
			p->rx_len = 0;
			p->rx_ovf = false;
		} else if (p->rx_len < sizeof(p->rx_acc)) {
			p->rx_acc[p->rx_len++] = b;
		} else {
			p->rx_ovf = true; /* oversize — drop to next delimiter */
		}
	}
}

/* ---- presence + liveness ------------------------------------------------- */

static bool nb_detect_level(struct nb_port *p)
{
	if (p->detect.port != NULL) {
		int v = gpio_pin_get_dt(&p->detect);

		return v > 0;
	}
	return p->detect_virt;
}

static void nb_service_detect(struct nb_port *p, uint32_t now)
{
	bool level = nb_detect_level(p);

	if (level != p->detect_last) {
		p->detect_last = level;
		if (!level) {
			p->ready = false;
			p->child = NB_CHILD_IDLE;
			p->sync_pending = false; /* resync on rejoin (§23) */
			p->awaiting_id = false;  /* re-request a short-id on rejoin (§12) */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
			nb_pulling = false;      /* re-pull on rejoin (§19) */
#endif
		}
		nb_run_actions(p, remappr_join_detect(&p->join, level, now), now);
	}
}

static void nb_service_liveness(struct nb_port *p, uint32_t now)
{
	/* Periodic heartbeat once the link is up. */
	if ((p->ready || p->child >= NB_CHILD_HELLO_SENT ||
	     p->join.state >= REMAPPR_JOIN_TIME_SYNC) &&
	    (now - p->last_hb_ms) >= CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_MS) {
		p->last_hb_ms = now;
		nb_send_heartbeat(p);
	}

	/* Departure: a READY port that has gone silent. Drive a synthetic
	 * DETECT deassert so the main side runs SYNTHESIZE_RELEASES (rule 21);
	 * the child side simply drops back to IDLE. */
	if (p->ready &&
	    (now - p->last_rx_ms) >= CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS) {
		LOG_WRN("%s: heartbeat lost — departing", p->name);
		p->ready = false;
		if (NB_IS_MAIN) {
			nb_run_actions(p, remappr_join_detect(&p->join, false, now),
				       now);
		} else {
			p->child = NB_CHILD_IDLE;
			p->sync_pending = false; /* resync on rejoin (§23) */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
			nb_pulling = false;      /* re-pull on rejoin (§19) */
#endif
		}
		/* Re-arm: the DETECT line may still be asserted (silent link,
		 * not an unplug). Force a fresh rising edge so the join retries
		 * if the peer comes back without a physical re-plug. */
		p->detect_last = false;
	}
}

/* ---- async UART callback ------------------------------------------------- */

static void nb_uart_cb(const struct device *dev, struct uart_event *evt,
		       void *user_data)
{
	struct nb_port *p = user_data;

	ARG_UNUSED(dev);

	switch (evt->type) {
	case UART_RX_RDY:
		ring_buf_put(&p->rx_rb, evt->data.rx.buf + evt->data.rx.offset,
			     evt->data.rx.len);
		k_sem_give(&nb_wake);
		break;
	case UART_RX_BUF_REQUEST:
		uart_rx_buf_rsp(p->uart, p->rx_buf[p->rx_next], NB_RX_CHUNK);
		p->rx_next ^= 1U;
		break;
	case UART_RX_DISABLED:
		/* Re-arm continuous reception. */
		p->rx_next = 1U;
		uart_rx_enable(p->uart, p->rx_buf[0], NB_RX_CHUNK,
			       1000); /* 1 ms idle flush */
		break;
	case UART_TX_DONE:
	case UART_TX_ABORTED:
		p->tx_busy = false;
		k_sem_give(&nb_wake);
		break;
	default:
		break;
	}
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
/* Drive the per-node election each tick: track link presence for the candidacy
 * hysteresis, kick off the campaign once stable, and advance the FSM clock
 * (T_elect, beacon/heartbeat, failover). */
static void nb_service_election(uint32_t now)
{
	bool present = false;

	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (nb_detect_level(&nb_ports[i])) {
			present = true;
			break;
		}
	}

	if (present && !nb_elect_link_seen) {
		remappr_election_link_up(&nb_elect, now);
		nb_elect_link_seen = true;
	} else if (!present && nb_elect_link_seen) {
		remappr_election_link_down(&nb_elect, now);
		nb_elect_link_seen = false;
	}

	if (remappr_election_state_get(&nb_elect) == REMAPPR_ELECT_IDLE &&
	    remappr_election_can_campaign(&nb_elect, now)) {
		nb_run_elect_actions(remappr_election_start(&nb_elect, now), now);
	}

	nb_run_elect_actions(remappr_election_tick(&nb_elect, now), now);
}
#endif

/* ---- thread -------------------------------------------------------------- */

static void nb_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		uint32_t now = nb_now();

		for (int i = 0; i < NB_PORT_COUNT; i++) {
			struct nb_port *p = &nb_ports[i];

			nb_service_detect(p, now);
			nb_drain_rx(p, now);
			nb_run_actions(p, remappr_join_tick(&p->join, now), now);
			nb_service_liveness(p, now);
			nb_kick_tx(p);
		}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
		nb_service_election(now);
		for (int i = 0; i < NB_PORT_COUNT; i++) {
			nb_kick_tx(&nb_ports[i]); /* drain election sends queued above */
		}
#endif

		k_sem_take(&nb_wake, K_MSEC(NB_TICK_MS));
	}
}

/* ---- public API ---------------------------------------------------------- */

void remappr_node_bus_set_input_sink(remappr_node_bus_input_cb cb, void *user)
{
	nb_sink_cb = cb;
	nb_sink_user = user;
}

int remappr_node_bus_add_control_handler(uint8_t type,
					 remappr_node_bus_control_cb cb,
					 void *user)
{
	struct nb_ctrl_handler *free_slot = NULL;

	if (cb == NULL) {
		return -EINVAL;
	}
	for (int i = 0; i < CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS; i++) {
		struct nb_ctrl_handler *hd = &nb_ctrl_handlers[i];

		if (hd->cb == cb && hd->type == type) {
			hd->user = user; /* idempotent re-register */
			return 0;
		}
		if (free_slot == NULL && hd->cb == NULL) {
			free_slot = hd;
		}
	}
	if (free_slot == NULL) {
		return -ENOMEM;
	}
	free_slot->type = type;
	free_slot->cb = cb;
	free_slot->user = user;
	return 0;
}

int remappr_node_bus_send_control(uint8_t type, uint16_t dst,
				  const uint8_t *payload, uint16_t len)
{
	if (!nb_inited) {
		return -ENODEV;
	}
	if (len > REMAPPR_CTRL_MAX_PAYLOAD) {
		return REMAPPR_NP_ETOOLONG;
	}
	if (len > 0 && payload == NULL) {
		return REMAPPR_NP_EINVAL;
	}

	/* Flood out every downstream port toward the leaves (§7). */
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (nb_ports[i].dir == NB_DOWNSTREAM) {
			nb_send_control(&nb_ports[i], type, dst, payload, len);
		}
	}

	/* Apply locally too: the originator (e.g. the main with its own strip)
	 * renders the verb it just issued, exactly as a receiving node would. */
	{
		struct remappr_ctrl_header h = {
			.len = len,
			.type = type,
			.src = NB_MY_NODE_ID,
			.dst = dst,
			.hop_limit = 8,
			.timestamp = nb_now() * 1000U,
		};

		nb_dispatch_control(&h, len ? payload : NULL);
	}
	return 0;
}

uint32_t remappr_node_bus_cluster_now_ms(void)
{
	/* A synced child reports its parent/root-corrected time so the whole tree
	 * shares one phase reference (§9); the root and any unsynced node fall back
	 * to local uptime. The sync filter runs in the 1 MHz domain (§23). */
	if (nb_upstream >= 0 && nb_ports[nb_upstream].ts.synced) {
		return remappr_timesync_to_root(&nb_ports[nb_upstream].ts,
						nb_ts_now()) / 1000U;
	}
	return nb_now();
}

int remappr_node_bus_submit_input(const struct remappr_input_event *ev)
{
	struct remappr_input_event local;

	if (!nb_inited || ev == NULL) {
		return -ENODEV;
	}

	if (nb_role_is_main()) {
		nb_deliver(ev);
		return 0;
	}

	if (nb_upstream < 0) {
		return -ENODEV;
	}

	local = *ev;
	local.src = (uint8_t)nb_ports[nb_upstream].my_short_id;
	{
		uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
		int n = remappr_input_event_frame(&local, frame, sizeof(frame));

		if (n <= 0) {
			return n;
		}
		nb_enqueue(&nb_ports[nb_upstream], frame, (uint16_t)n,
			   REMAPPR_TX_INPUT);
	}
	return 0;
}

int remappr_node_bus_set_detect(uint8_t port_index, bool present)
{
	if (port_index >= NB_PORT_COUNT) {
		return -EINVAL;
	}
	nb_ports[port_index].detect_virt = present;
	k_sem_give(&nb_wake);
	return 0;
}

uint8_t remappr_node_bus_port_count(void)
{
	return NB_PORT_COUNT;
}

bool remappr_node_bus_port_ready(uint8_t port_index)
{
	if (port_index >= NB_PORT_COUNT) {
		return false;
	}
	return nb_ports[port_index].ready;
}

bool remappr_node_bus_is_main(void)
{
	return nb_role_is_main();
}

uint32_t remappr_node_bus_role(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	return remappr_election_role(&nb_elect);
#else
	return NB_IS_MAIN ? REMAPPR_ROLE_CLUSTER_MAIN
			  : (REMAPPR_ROLE_SATELLITE | REMAPPR_ROLE_ROUTER);
#endif
}

int remappr_node_bus_load_config(const uint8_t *blob, size_t len)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	int rc;

	if (!nb_inited || blob == NULL || len == 0 || len > NB_CFG_MAX) {
		return -EINVAL;
	}
	rc = remappr_config_store_stage_begin(&nb_store);
	if (rc == REMAPPR_STORE_OK) {
		rc = remappr_config_store_stage_write(&nb_store, blob, len);
	}
	if (rc == REMAPPR_STORE_OK) {
		rc = remappr_config_store_commit(&nb_store);
	}
	if (rc != REMAPPR_STORE_OK) {
		(void)remappr_config_store_rollback(&nb_store);
		return -EINVAL;
	}
	nb_cfg_refresh_ident();
	return 0;
#else
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return -ENOTSUP;
#endif
}

uint32_t remappr_node_bus_config_version(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	return nb_cfg_version;
#else
	return 0;
#endif
}

uint32_t remappr_node_bus_config_crc(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	return nb_cfg_crc;
#else
	return 0;
#endif
}

static int nb_port_setup(struct nb_port *p, int index)
{
	if (!device_is_ready(p->uart)) {
		LOG_ERR("%s: UART not ready", p->name);
		return -ENODEV;
	}

	ring_buf_init(&p->rx_rb, sizeof(p->rx_rb_data), p->rx_rb_data);
	remappr_tx_queue_init(&p->txq, p->tx_slots,
			      CONFIG_REMAPPR_NODE_BUS_TX_DEPTH);
	remappr_join_init(&p->join, &p->join_cfg);
	remappr_timesync_init(&p->ts);
	p->sync_pending = false;

	if (p->detect.port != NULL) {
		if (!gpio_is_ready_dt(&p->detect)) {
			LOG_ERR("%s: DETECT GPIO not ready", p->name);
			return -ENODEV;
		}
		gpio_pin_configure_dt(&p->detect, GPIO_INPUT);
	} else {
		/* No detect line (e.g. native-pty): present by default; the
		 * harness/test may flip it via remappr_node_bus_set_detect(). */
		p->detect_virt = true;
	}

	if (p->dir == NB_UPSTREAM) {
		nb_upstream = index;
	}

	uart_callback_set(p->uart, nb_uart_cb, p);
	p->rx_next = 1U;
	return uart_rx_enable(p->uart, p->rx_buf[0], NB_RX_CHUNK, 1000);
}

int remappr_node_bus_init(void)
{
	if (nb_inited) {
		return 0;
	}

	for (int i = 0; i < NB_PORT_COUNT; i++) {
		struct nb_port *p = &nb_ports[i];

		p->join_cfg.debounce_ms = CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS;
		p->join_cfg.hello_timeout_ms =
			CONFIG_REMAPPR_NODE_BUS_HELLO_TIMEOUT_MS;
		p->join_cfg.local_proto_min = REMAPPR_NODE_PROTO_VERSION;
		p->join_cfg.local_proto_max = REMAPPR_NODE_PROTO_VERSION;
		p->join_cfg.assign_short_id = p->assign_short_id;
		p->join_cfg.local_config_hash = 0; /* §19 config hash is M5 */

		int rc = nb_port_setup(p, i);

		if (rc != 0) {
			return rc;
		}
	}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	/* Seed the election score from Kconfig (§6). The UID mirrors the HELLO
	 * UID so the inverted-UID tiebreak orders nodes by node-id. */
	nb_elect_cfg.self.transport_class =
		(uint8_t)CONFIG_REMAPPR_NODE_BUS_TRANSPORT_CLASS;
	nb_elect_cfg.self.config_priority =
		(uint8_t)CONFIG_REMAPPR_NODE_BUS_MAIN_PRIORITY;
	nb_elect_cfg.self.config_crc_valid = false; /* set once §19 sync lands */
	nb_elect_cfg.self.uid_len = 4;
	nb_elect_cfg.self.uid[0] = (uint8_t)(NB_MY_NODE_ID & 0xFF);
	nb_elect_cfg.self.uid[1] = (uint8_t)(NB_MY_NODE_ID >> 8);
	nb_elect_cfg.self.uid[2] = 0xAA;
	nb_elect_cfg.self.uid[3] = 0x55;
	nb_elect_cfg.my_node_id = NB_MY_NODE_ID;
	nb_elect_cfg.t_elect_ms = CONFIG_REMAPPR_NODE_BUS_T_ELECT_MS;
	nb_elect_cfg.heartbeat_ms = CONFIG_REMAPPR_NODE_BUS_ELECT_HEARTBEAT_MS;
	nb_elect_cfg.heartbeat_miss_limit =
		(uint8_t)CONFIG_REMAPPR_NODE_BUS_ELECT_MISS_LIMIT;
	nb_elect_cfg.candidacy_stable_ms =
		CONFIG_REMAPPR_NODE_BUS_CANDIDACY_STABLE_MS;
	nb_elect_cfg.demotion_delay_ms = CONFIG_REMAPPR_NODE_BUS_DEMOTION_DELAY_MS;
	nb_elect_cfg.handover_min_interval_ms =
		CONFIG_REMAPPR_NODE_BUS_HANDOVER_MIN_INTERVAL_MS;
	remappr_election_init(&nb_elect, &nb_elect_cfg);
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	/* Dual-slot config store over the RAM backend; empty until a blob is
	 * loaded (remappr_node_bus_load_config) or pulled from the parent (§19). */
	(void)remappr_config_store_init(&nb_store, &nb_cfg_be, nb_cfg_scratch,
					NB_CFG_MAX);
	nb_pulling = false;
	nb_cfg_refresh_ident();
#endif

	k_thread_create(&nb_thread, nb_stack,
			K_THREAD_STACK_SIZEOF(nb_stack), nb_thread_fn,
			NULL, NULL, NULL,
			CONFIG_REMAPPR_NODE_BUS_THREAD_PRIO, 0, K_NO_WAIT);
	k_thread_name_set(&nb_thread, "node_bus");

	nb_inited = true;
	LOG_INF("node_bus up: %d port(s), role=%s, node-id=%u", NB_PORT_COUNT,
		NB_IS_MAIN ? "main" : "node", NB_MY_NODE_ID);
	return 0;
}
