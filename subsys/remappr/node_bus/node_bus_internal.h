/*
 * Remappr node-bus subsystem — INTERNAL shared declarations (not a public API).
 *
 * The node_bus glue is split across translation units for navigability: node_bus.c
 * is the core (port table + all file-scope state, small helpers, TX path, join
 * action dispatch, time-sync send, presence/liveness, the async-UART callback,
 * the service thread and the public API + init); node_bus_election.c owns the §6
 * election control-plane; node_bus_config_sync.c owns the §19 config-replication
 * exchange; node_bus_rx.c owns the ingress packet pipeline (input + CONTROL
 * dispatch + §12 short-id routing + COBS deframing).
 *
 * Unlike the radio_link/dongle_hub splits, node_bus keeps mutable state in
 * file-scope statics rather than a caller-owned struct, so the few data and
 * helpers that cross the TU boundaries lose their `static` and are declared here.
 * All such state stays DEFINED in exactly one owning TU (node_bus.c core) and is
 * reached from the other TUs through these externs — never duplicated. The names
 * are already `nb_`-prefixed, so nothing leaks a generic symbol into the global
 * namespace. Module-private helpers stay `static` in their own TU.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_NODE_BUS_INTERNAL_H_
#define REMAPPR_NODE_BUS_INTERNAL_H_

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/ring_buffer.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/node_election.h>
#include <remappr/node_timesync.h>
#include <remappr/config_sync.h>

/* ---- shared compile-time topology ---------------------------------------- */
#define NB_PORT_COUNT     DT_NUM_INST_STATUS_OKAY(remappr_node_bus_port)
#define NB_RX_CHUNK       64
#define NB_RX_RING_BYTES  256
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
	uint8_t  kind;     /* enum remappr_input_kind — so a release is synthesized
			    * with the right kind, and §5.2 reconcile touches keys only */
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

	/* --- §N4b-2: peer status observed over the bus --- */
	uint32_t peer_caps;         /* remote HELLO.caps (REMAPPR_NODE_CAP_*) */
	uint8_t  peer_role;         /* 1 = coordinator, 0 = follower (see below) */
	uint16_t peer_term;         /* peer election term (0 without election) */
	uint8_t  peer_flags;        /* REMAPPR_NODE_HB_FLAG_* from the last HEARTBEAT */
	bool     peer_status_seen;  /* a ROLE_STATUS tail has been parsed at least once */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
	/* --- §8 (N6) runtime baud switch (state machine in node_bus.c) --- */
	uint32_t baud_cur;       /* live USART baud (seeded from DT current-speed)   */
	uint32_t baud_target;    /* profile-requested baud (0 = none set yet)        */
	uint32_t baud_prev;      /* baud to revert to if a switch goes silent        */
	uint32_t baud_deadline;  /* ms: give-up / revert deadline (0 = no switch)    */
	uint32_t baud_switch_rx; /* last_rx_ms snapshot at switch (confirm detector) */
	uint8_t  baud_phase;     /* enum nb_baud_phase (node_bus.c)                  */
	uint8_t  baud_retries;   /* REQ attempts made without an ACK                 */
#endif
};

/* §N4b-2: length of the config-ident base that precedes the HEARTBEAT status
 * tail — version+crc32 with config-sync, else the bare config hash. The
 * ROLE_STATUS tail (REMAPPR_NODE_HB_STATUS_TAIL_LEN) is appended after it. */
#define NB_HB_BASE_LEN \
	(IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) ? 8U : 4U)

/* The devicetree port table + the upstream-port index (defined in node_bus.c). */
extern struct nb_port nb_ports[];
extern int nb_upstream;

/* ---- core helpers shared with the split TUs (defined in node_bus.c) ------- */
void nb_send_control(struct nb_port *p, uint8_t type, uint16_t dst,
		     const uint8_t *payload, uint16_t len);
void nb_synthesize_releases(struct nb_port *p);
bool nb_detect_level(struct nb_port *p);

/* TX path + join action dispatch + input delivery, reached from node_bus_rx.c. */
void nb_deliver(const struct remappr_input_event *ev);
void nb_track_press(struct nb_port *p, const struct remappr_input_event *ev);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
/* §5.2 loss-repair. STATE_SNAPSHOT payload = the forwarded held-KEY set:
 *   u8 count, then count × { u8 src, u16 input_id (LE) }.
 * Keys only — the stuck-key concern; consumer/pointer edges are not snapshotted. */
#define NB_SNAPSHOT_ENTRY_WIRE 3U

/* Track a KEY event this node forwards upstream so it can re-advertise the held
 * set; called from both forward paths (local submit + relayed rx). node_bus.c. */
void nb_fwd_track(const struct remappr_input_event *ev);

/* Coordinator: fold a child's STATE_SNAPSHOT into that port's pressed tracker —
 * press a lost-press key, release a stuck (lost-release) key. node_bus.c. */
void nb_reconcile_snapshot(struct nb_port *p, const uint8_t *payload, uint16_t len);
#endif
void nb_enqueue(struct nb_port *p, const uint8_t *frame, uint16_t len,
		enum remappr_tx_class cls);
void nb_send_hello(struct nb_port *p);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
void nb_rehello_all(void); /* §6 N5b: re-advertise caps after a role/mode change */
#endif
void nb_send_sync_req(struct nb_port *p);
void nb_send_sync_resp(struct nb_port *p, uint32_t t1, uint32_t t2);
uint16_t nb_alloc_short_id(void);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A: record a joining node's granted short-id -> hardware UID (and the
 * geometry it declared about itself, when its HELLO carried the tail) so the RX
 * resolve path (remappr_node_bus_src_uid / _src_geometry) can map ev->src back to
 * its cluster node. Called from the main-side HELLO grant (node_bus_rx.c). */
void nb_cluster_src_learn(uint8_t src, const struct remappr_hello *hello);
/* §N4c: drop a departed child's identity and notify the departure observer, so a
 * coordinator can release the cluster range it placed that node in. */
void nb_cluster_src_forget(uint8_t src);
#endif
void nb_run_actions(struct nb_port *p, uint32_t actions, uint32_t now);
void nb_dispatch_control(const struct remappr_ctrl_header *h,
			 const uint8_t *payload);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
/* §8 (N6) baud renegotiation ingress, driven from node_bus_rx.c on REQ/ACK. */
void nb_baud_on_req(struct nb_port *p, const uint8_t *payload, uint16_t len);
void nb_baud_on_ack(struct nb_port *p, const uint8_t *payload, uint16_t len);
#endif

/* The ingress pipeline entry point (node_bus_rx.c), drained by the core thread. */
void nb_drain_rx(struct nb_port *p, uint32_t now);

/* ---- §6 election control-plane (node_bus_election.c) ---------------------- */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
/* Election FSM state lives in the core TU; the control-plane reaches it here. */
extern struct remappr_election        nb_elect;
extern struct remappr_election_config nb_elect_cfg;
extern bool                           nb_elect_link_seen;

void nb_handle_election(struct remappr_ctrl_header *h, const uint8_t *payload,
		       uint32_t now);
void nb_service_election(uint32_t now);
#endif

/* ---- §6 election/roster MAC (node_bus_elect_mac.c, N5b) ------------------- */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECT_MAC)
/* Cluster PSK accessor (the key lives in the core TU); returns the present flag,
 * *psk_out points at the REMAPPR_CLUSTER_PSK_LEN-byte key. */
bool nb_cluster_psk_get(const uint8_t **psk_out);
/* Append the REMAPPR_ELECT_MAC_LEN-byte HMAC tag over (label ‖ type ‖ payload) in
 * place, growing *len; a no-op returning 0 when no PSK is provisioned. Returns
 * -ENOMEM if @p cap cannot hold the tag, -EIO on a crypto failure. */
int  nb_elect_mac_append(uint8_t type, uint8_t *payload, uint16_t *len,
			 uint16_t cap);
/* True iff an inbound control payload may be admitted to the FSM/roster cache: a
 * verified tag when this node holds a PSK, or unconditionally when the cluster is
 * unauthenticated (no PSK). A held-PSK node drops an un-MAC'd / bad-MAC message. */
bool nb_elect_mac_ok(uint8_t type, const uint8_t *payload, uint16_t len);
#else
static inline int nb_elect_mac_append(uint8_t type, uint8_t *payload,
				      uint16_t *len, uint16_t cap)
{
	(void)type; (void)payload; (void)len; (void)cap;
	return 0;
}
static inline bool nb_elect_mac_ok(uint8_t type, const uint8_t *payload,
				   uint16_t len)
{
	(void)type; (void)payload; (void)len;
	return true;
}
#endif

/* ---- §5 cluster-roster plane (node_bus_roster.c) -------------------------- */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ROSTER)
int  nb_roster_init(void);
void nb_roster_on_become_main(void);
void nb_roster_on_become_follower(void);
void nb_roster_on_member(uint16_t short_id);
#else
static inline int  nb_roster_init(void) { return 0; }
static inline void nb_roster_on_become_main(void) {}
static inline void nb_roster_on_become_follower(void) {}
static inline void nb_roster_on_member(uint16_t short_id)
{
	(void)short_id;
}
#endif

/* ---- §19 config replication (node_bus_config_sync.c) --------------------- */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
#include <remappr/config_store.h>

#define NB_CFG_MAX  CONFIG_REMAPPR_NODE_BUS_CONFIG_MAX_BYTES

/* The config identity (version, crc) + dual-slot store + puller reassembly buffer
 * + receiver + in-progress flag live in the core TU; the §19 exchange reaches
 * them here. The RAM slots, scratch and flash backend stay private to the core. */
extern uint8_t nb_cfg_reasm[NB_CFG_MAX];
extern struct remappr_config_store nb_store;
extern struct remappr_cfgsync_rx   nb_rx;
extern bool     nb_pulling;
extern uint32_t nb_cfg_version;
extern uint32_t nb_cfg_crc;

void nb_cfg_refresh_ident(void);
void nb_cfg_serve_req(struct nb_port *p, const uint8_t *payload, uint16_t len);
void nb_cfg_on_parent_ident(struct nb_port *p, uint32_t version, uint32_t crc);
void nb_cfg_on_chunk(struct nb_port *p, const uint8_t *payload, uint16_t len);
#endif

/* ---- shared static-inline helpers ---------------------------------------- */

/* Free-running ~1 MHz (microsecond) timestamp for the PTP exchange (§23 — the
 * sync clock is the HF cycle counter, never the millisecond uptime). Wrap-safe
 * u32; on STM32 a dedicated 1 MHz timer/sync-pin replaces this (M4-on-hardware). */
static inline uint32_t nb_ts_now(void)
{
	return k_cyc_to_us_near32(k_cycle_get_32());
}

#if !IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
/* Config-blob role override (defined in node_bus.c): -1 unset, 0 follower,
 * 1 coordinator. See remappr_node_bus_set_main. */
extern int8_t nb_role_ovr;

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
/* §N5a: set once this follower has promoted itself to standalone-main after its
 * coordinator (upstream parent) departed; cleared on a stable rejoin. Forces
 * nb_role_is_main() true while set, without disturbing the configured role
 * (nb_role_ovr) so the original role is restored on demote. Defined in
 * node_bus.c, written only by the node_bus thread. */
extern bool nb_degraded;

/* §N5a: refresh every port's last-rx stamp so this node's own known stall (a
 * config COMMIT flash erase, which starves the node_bus thread) is not mistaken
 * for a parent departure once the thread resumes. Called from the commit paths. */
void nb_refresh_rx_all(void);
#endif
#endif

/* The runtime input-consuming role: the live election outcome when election is
 * enabled, else a §N5a degrade override, else the config-blob override, else the
 * static Kconfig pin. */
static inline bool nb_role_is_main(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	return (remappr_election_role(&nb_elect) & REMAPPR_ROLE_CLUSTER_MAIN) != 0;
#elif IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	return nb_degraded ||
	       (nb_role_ovr >= 0 ? (nb_role_ovr != 0) : NB_IS_MAIN);
#else
	return nb_role_ovr >= 0 ? (nb_role_ovr != 0) : NB_IS_MAIN;
#endif
}

#endif /* REMAPPR_NODE_BUS_INTERNAL_H_ */
