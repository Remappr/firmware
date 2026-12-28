/*
 * Remappr node-bus subsystem — INTERNAL shared declarations (not a public API).
 *
 * The node_bus glue is split across translation units for navigability: node_bus.c
 * is the core (port table + all file-scope state, small helpers, TX path, join
 * action dispatch, time-sync send, presence/liveness, the async-UART callback,
 * the service thread and the public API + init); node_bus_election.c owns the §6
 * election control-plane; node_bus_config_sync.c owns the §19 config-replication
 * exchange; node_bus_rx.c owns the ingress packet pipeline (input + CONTROL
 * dispatch + §12 short-id routing + COBS deframing); node_bus_uart.c is the UART
 * cluster-link transport behind struct remappr_clink_ops (device model §8.1).
 *
 * Unlike the radio_link/dongle_hub splits, node_bus keeps mutable state in
 * file-scope statics rather than a caller-owned struct, so the few data and
 * helpers that cross the TU boundaries lose their `static` and are declared here.
 * All such state stays DEFINED in exactly one owning TU (node_bus.c core) and is
 * reached from the other TUs through these externs — never duplicated. The names
 * are already `nb_`-prefixed, so nothing leaks a generic symbol into the global
 * namespace. Module-private helpers stay `static` in their own TU.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
#define NB_PORT_COUNT     (DT_NUM_INST_STATUS_OKAY(remappr_node_bus_port) + \
			   DT_NUM_INST_STATUS_OKAY(remappr_cluster_port))
#define NB_RX_CHUNK       64
#define NB_RX_RING_BYTES  256
#define NB_PRESSED_MAX    16

#define NB_IS_MAIN        IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_MAIN)
#define NB_MY_NODE_ID     ((uint16_t)CONFIG_REMAPPR_NODE_BUS_NODE_ID)

/* Short-ids (§12) are the 1-byte INPUT_EVENT source: 1..NB_SID_MAX, 0 = none. */
#define NB_SID_MAX        0xFEU
#define NB_SID_WORDS      ((NB_SID_MAX / 32U) + 1U)

/* A port's side of the topology. The values follow the devicetree "direction"
 * enum. NB_AUTO is devicetree-only: an auto port runs as DOWNSTREAM or UPSTREAM
 * (dir_auto set) and turns when the node's role does (§8.2). */
enum nb_direction {
	NB_DOWNSTREAM = 0, /* faces children — this node parents them (join + serve) */
	NB_UPSTREAM,       /* faces the parent / main — this node joins as a child */
	NB_AUTO,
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

struct nb_port;

/* §8.1: one cluster-link transport, the byte pipe under the COBS/CRC framing.
 * A backend feeds rx_rb (then gives nb_wake) and clears tx_busy once the frame
 * in tx_active has left. rate_get / reconfigure back the §8 baud switch and are
 * NULL where it is not built. present (NULL = the detect GPIO or line) says the
 * peer is reachable; service (NULL = none) runs once per node-bus pass. */
struct remappr_clink_ops {
	int  (*tx_start)(struct nb_port *p, size_t len);
	int  (*rx_start)(struct nb_port *p);
	void (*rx_stop)(struct nb_port *p);
	int  (*rate_get)(struct nb_port *p, uint32_t *rate);
	int  (*reconfigure)(struct nb_port *p, uint32_t rate);
	bool (*present)(struct nb_port *p);
	void (*service)(struct nb_port *p, uint32_t now);
	/* The link encrypts and authenticates every frame (ESB CTRL session,
	 * BLE at L2+): only such a port may carry the cluster key (F7). */
	bool sealed;
};

extern const struct remappr_clink_ops nb_uart_ops; /* node_bus_uart.c */
extern const struct remappr_clink_ops nb_esb_ops;  /* node_bus_esb.c (ESB peer) */
extern const struct remappr_clink_ops nb_ble_ops;  /* node_bus_ble.c (BLE peer) */
extern struct k_sem nb_wake;                       /* wakes the node_bus thread */

struct nb_port {
	/* --- devicetree-fixed --- */
	const struct remappr_clink_ops *link;
	const struct device  *bus;     /* the UART (SPI, I2C) under it; NULL for radio */
	struct gpio_dt_spec    detect; /* .port == NULL when absent */
	enum nb_direction      dir;    /* never NB_AUTO at run time */
	bool                   dir_auto; /* dir follows the role (direction: auto) */
	const char            *name;
	uint16_t               assign_short_id;

	/* --- RX --- */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_UART_ASYNC)
	uint8_t  rx_buf[2][NB_RX_CHUNK];
	uint8_t  rx_next;
#endif
	bool     rx_ovf;
	bool     rx_stop;   /* do not re-arm on UART_RX_DISABLED (failed init) */
	struct ring_buf rx_rb;
	uint8_t  rx_rb_data[NB_RX_RING_BYTES];
	uint8_t  rx_acc[REMAPPR_CTRL_FRAME_MAX];
	size_t   rx_len;
	uint32_t rx_drops;  /* bytes the link delivered but the ring had no room for */

	/* --- TX ---
	 * txq is pushed from any thread (the engine's submit_input, the UI services'
	 * send_control) and popped by the node_bus thread, so every queue access and
	 * the tx_busy handshake with the UART callback hold tx_lock. */
	struct k_spinlock tx_lock;
	struct remappr_tx_slot tx_slots[CONFIG_REMAPPR_NODE_BUS_TX_DEPTH];
	struct remappr_tx_queue txq;
	uint8_t  tx_active[REMAPPR_TX_SLOT_SIZE];
	volatile bool tx_busy;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_UART_IRQ)
	uint16_t tx_len;    /* bytes of tx_active in flight (interrupt backend) */
	uint16_t tx_off;    /* bytes already handed to the TX FIFO */
#endif

	/* --- join / liveness --- */
	struct remappr_join        join;     /* main side */
	struct remappr_join_config join_cfg;
	enum nb_child_state        child;    /* child side */
	uint16_t  my_short_id;               /* assigned to us by the main */

	/* --- multi-hop short-ID allocation (§12): a relay defers a downstream
	 * child's join until the main grants a globally-unique short-id. --- */
	struct remappr_hello pending_hello;  /* the child's HELLO, held until granted */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FORGET)
	bool      removed;                   /* CLUSTER_REMOVED came: deaf until the bond goes */
	uint32_t  removed_ms;
#endif
	bool      awaiting_id;               /* a ROUTE_UPDATE request is outstanding */
	uint32_t  awaiting_since;            /* ms the request went out (grant wait bound) */

	/* --- main only: the short-ids minted through this port — its direct child's
	 * and every relayed descendant's — so a departure frees the whole subtree's. */
	uint32_t  sid_owned[NB_SID_WORDS];

	/* --- time-sync (§23): child measures its offset to the parent --- */
	struct remappr_timesync ts;          /* child clock-sync filter/state */
	uint32_t  sync_t1;                   /* child: outstanding SYNC_REQ tx stamp */
	uint32_t  last_sync_ms;              /* child: when the last SYNC_REQ went out */
	bool      sync_pending;              /* child: a SYNC_REQ is awaiting its RESP */
	bool      detect_virt;               /* virtual DETECT level (no GPIO) */
	bool      detect_last;               /* debounced level last seen */
	bool      ready;
	uint32_t  last_rx_ms;
	uint32_t  last_hb_ms;
	uint32_t  last_probe_ms;             /* parent: last re-probe of an abandoned join */

	/* --- rule-21 pressed-key tracker --- */
	struct nb_pressed pressed[NB_PRESSED_MAX];
	uint8_t  pressed_count;

	/* --- §N4b-2: peer status observed over the bus --- */
	uint32_t peer_caps;         /* remote HELLO.caps (REMAPPR_NODE_CAP_*) */
	uint16_t peer_positions;    /* a parent's HELLO rows x cols (0 = not declared) */
	uint8_t  peer_role;         /* 1 = coordinator, 0 = follower (see below) */
	uint16_t peer_term;         /* peer election term (0 without election) */
	uint8_t  peer_flags;        /* REMAPPR_NODE_HB_FLAG_* from the last HEARTBEAT */
	bool     peer_status_seen;  /* a ROLE_STATUS tail has been parsed at least once */
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_POWER)
	/* --- §5.8 cluster power, from the peer's HEARTBEAT power byte --- */
	bool     power_held;        /* a child's HELD, counted as one local hold */
	bool     power_seen;        /* a parent's power byte has been parsed */
	uint8_t  power_level;       /* that parent's applied level */
#endif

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

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	/* --- §9.2 function reports (node_bus_fn_report.c) --- */
	uint32_t fnr_peer_functions; /* child: the parent's HELLO function bits */
	uint32_t fnr_said_ms;    /* parent: when the last HELLO went to the child */
	uint8_t  fnr_said;       /* parent: the answer it carried */
	uint8_t  fnr_known;      /* parent: the one the child's last heartbeat names */
#endif
};

/* §N4b-2: length of the config-ident base that precedes the HEARTBEAT status
 * tail — version+crc32 with config-sync, else the bare config hash. The
 * ROLE_STATUS tail (REMAPPR_NODE_HB_STATUS_TAIL_LEN) is appended after it. */
#define NB_HB_BASE_LEN \
	(IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) ? 8U : 4U)

/* The devicetree port table + the upstream-port index (defined in node_bus.c). */
extern struct nb_port nb_ports[];

/* CLUSTER.FORGET (F7): the coordinator's job and the member's answer. Only a
 * peer link (ESB, BLE) holds a bond to drop, so only such images build it. */
#define NB_FORGET IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FORGET)
#if NB_FORGET
/* A removed member ignores its ex-coordinator this long: the bond outlives the
 * notice by a grace, in which it would be handed the key and id again. */
#define NB_REMOVED_DEAF_MS 2000U
void nb_forget_service(uint32_t now);
void nb_forget_on_removed(struct nb_port *p, uint16_t len);
#endif

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_XFER)
/* The cluster key handed down the node bus (device JSON v2 F7,
 * node_bus_cluster_key.c): made by the device, or by the app (offer). */
void nb_ckey_init(void);
void nb_ckey_service_offer(void);
bool nb_ckey_held(void);
void nb_ckey_mint_if_none(void);
void nb_ckey_send_all(void);
void nb_ckey_on_xfer(struct nb_port *p, const uint8_t *payload, uint16_t len);
/* A ROLE_ANNOUNCE came in on @p p: ask for the key if its MAC is not ours. */
void nb_ckey_on_beacon(struct nb_port *p, uint16_t len, bool mac_ok, uint32_t now);
/* A key exchange is under way: the coordinator is alive, do not campaign. */
bool nb_ckey_hold_election(uint32_t now);
void nb_ckey_on_req(struct nb_port *p, const uint8_t *payload, uint16_t len);
void nb_ckey_on_sealed(struct nb_port *p, const uint8_t *payload, uint16_t len);
bool nb_ckey_rekey(void);
void nb_ckey_forget(void);
void nb_ckey_test_forget(void); /* CONFIG_ZTEST only */
#else
static inline void nb_ckey_init(void) {}
static inline void nb_ckey_mint_if_none(void) {}
static inline void nb_ckey_send_all(void) {}
static inline void nb_ckey_forget(void) {}
static inline void nb_ckey_on_beacon(struct nb_port *p, uint16_t len, bool mac_ok,
				     uint32_t now)
{
	(void)p;
	(void)len;
	(void)mac_ok;
	(void)now;
}
static inline bool nb_ckey_hold_election(uint32_t now)
{
	(void)now;
	return false;
}
#endif
extern int nb_upstream;

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
/* §9.2 function reports (node_bus_fn_report.c), node_bus thread only. */
/* The next report for @p p into @p frame, asked only when its TX queue is empty.
 * @return the frame's length, 0 = none. */
int nb_fnr_take(const struct nb_port *p, uint8_t *frame, size_t cap);
/* The thread's sleep: @p tick, or less when a report is due before it. */
k_timeout_t nb_fnr_timeout(k_timeout_t tick);
void nb_fnr_on_report(struct nb_port *p, const struct remappr_ctrl_header *h,
		      const uint8_t *payload);
/* Main: whether @p id was minted through @p p (node_bus.c). */
bool nb_fnr_owns(const struct nb_port *p, uint16_t id);
void nb_fnr_departed(const struct nb_port *p);
/* Our parent gave us an id (again): it does not know our state. */
void nb_fnr_rejoined(void);
void nb_fnr_hello_fill(struct nb_port *p, struct remappr_hello *hello);
void nb_fnr_service(struct nb_port *p, uint32_t now);
/* The status flags our HEARTBEAT adds on @p p, and a peer's that came in on it. */
uint8_t nb_fnr_heartbeat_flags(const struct nb_port *p);
void nb_fnr_on_heartbeat(struct nb_port *p, uint8_t flags);
#endif

/* ---- core helpers shared with the split TUs (defined in node_bus.c) ------- */
/* Frame + queue one CONTROL frame on @p p. @return 0, REMAPPR_NP_EFULL when the
 * port's queue is full (CONTROL is never evicted, so the frame was NOT sent — an
 * exchange that must complete retries on its own), or another negative error. */
int  nb_send_control(struct nb_port *p, uint8_t type, uint16_t dst,
		     const uint8_t *payload, uint16_t len);
void nb_synthesize_releases(struct nb_port *p);
bool nb_detect_level(struct nb_port *p);

/* TX path + join action dispatch + input delivery, reached from node_bus_rx.c. */
void nb_deliver(const struct remappr_input_event *ev);
/* @return false when @p ev is a press the full tracker cannot hold: drop it, since
 * a departure could never release it (rule 21). */
bool nb_track_press(struct nb_port *p, const struct remappr_input_event *ev);
#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
/* One input event received on @p p (node_bus_rx.c): the joined-port check, press
 * tracking and delivery or forwarding. Node-bus thread only. */
void nb_handle_input(struct nb_port *p, const struct remappr_input_event *ev);
/* §8.4 time base: the offset to the coordinator from its last beacon, as a
 * sample for the esb-peer port's filter. false without a fresh beacon. */
bool nb_esb_time_sample(uint32_t now, struct remappr_sync_sample *s);
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_PEER)
#include <remappr/cluster_ns.h>
/* The cluster link value of a peer port (§8.4, §8.5), 0 for any other port. */
static inline uint8_t nb_peer_link(const struct nb_port *p)
{
#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
	if (p->link == &nb_esb_ops) {
		return REMAPPR_CLUSTER_LINK_ESB_PEER;
	}
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_BLE_PEER)
	if (p->link == &nb_ble_ops) {
		return REMAPPR_CLUSTER_LINK_BLE_PEER;
	}
#endif
	return 0U;
}
#endif
/* Frame @p ev and queue it out the upstream port (and, with §5.2 loss-repair,
 * record it in the held-key snapshot under the same lock). -ENODEV without an
 * upstream port; a negative node_proto error if the event cannot be framed. */
int  nb_forward_upstream(const struct remappr_input_event *ev);
/* Originate a CONTROL verb from this node: flood it out every downstream port (or
 * every port, when @p all_ports — the §5 roster must reach a main's upstream side
 * too) and apply it locally. The engine of remappr_node_bus_send_control(). */
int  nb_originate_control(uint8_t type, uint16_t dst, const uint8_t *payload,
			  uint16_t len, bool all_ports);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
/* §5.2 loss-repair. STATE_SNAPSHOT payload = the forwarded held-KEY set:
 *   u8 count, then count × { u8 src, u16 input_id (LE) }.
 * Keys only — the stuck-key concern; consumer/pointer edges are not snapshotted. */
#define NB_SNAPSHOT_ENTRY_WIRE 3U

/* Coordinator: fold a child's STATE_SNAPSHOT into that port's pressed tracker —
 * press a lost-press key, release a stuck (lost-release) key. node_bus.c. */
void nb_reconcile_snapshot(struct nb_port *p, const uint8_t *payload, uint16_t len);
#endif
int  nb_enqueue(struct nb_port *p, const uint8_t *frame, uint16_t len,
		enum remappr_tx_class cls);
void nb_send_hello(struct nb_port *p);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
void nb_rehello_all(void); /* §6 N5b: re-advertise caps after a role/mode change */
#endif
void nb_send_sync_req(struct nb_port *p, uint32_t now);
void nb_send_sync_resp(struct nb_port *p, uint32_t t1, uint32_t t2);
/* Main only: mint a short-id owned by downstream port @p via (0 = none free), and
 * hand one back (a relay's ROUTE_RELEASE / a refused join). The release drops the
 * id's roster entry and mode-A identity too; it is a no-op for an id @p via does
 * not own. */
uint16_t nb_alloc_short_id(struct nb_port *via);
void nb_release_short_id(struct nb_port *via, uint16_t id);
/* Relay: tell the main a short-id it granted for downstream port @p nonce is free
 * again (a departed child, or a grant for a request this relay dropped). */
void nb_route_release(uint8_t nonce, uint16_t short_id);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A: record a joining node's granted short-id -> hardware UID (and the
 * geometry it declared about itself, when its HELLO carried the tail) so the RX
 * resolve path (remappr_node_bus_src_uid / _src_geometry) can map ev->src back to
 * its cluster node. Called from the main-side HELLO grant (node_bus_rx.c). */
void nb_cluster_src_learn(uint8_t src, const struct remappr_hello *hello);
/* §N4c: drop a departed child's identity and notify the departure observer, so a
 * coordinator can release the cluster range it placed that node in. */
void nb_cluster_src_forget(uint8_t src);
#else
static inline void nb_cluster_src_forget(uint8_t src)
{
	(void)src;
}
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

void nb_handle_election(struct nb_port *p, struct remappr_ctrl_header *h,
		       const uint8_t *payload, uint32_t now);
void nb_service_election(uint32_t now);
void nb_elect_refresh_class(void);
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
/* Main: drop a departed member without flooding (returns true if it was listed);
 * nb_roster_publish() then floods the table once for a batch of drops. */
bool nb_roster_drop_member(uint16_t short_id);
void nb_roster_publish(void);
#else
static inline int  nb_roster_init(void) { return 0; }
static inline void nb_roster_on_become_main(void) {}
static inline void nb_roster_on_become_follower(void) {}
static inline void nb_roster_on_member(uint16_t short_id)
{
	(void)short_id;
}
static inline bool nb_roster_drop_member(uint16_t short_id)
{
	(void)short_id;
	return false;
}
static inline void nb_roster_publish(void) {}
#endif

/* ---- §19 config replication (node_bus_config_sync.c) --------------------- */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
#include <remappr/config_store.h>

#include <remappr/cluster_ns.h> /* REMAPPR_CLUSTER_REFUSE_* */

#define NB_CFG_MAX  CONFIG_REMAPPR_NODE_BUS_CONFIG_MAX_BYTES

/* The config identity (version, crc) + config source + puller reassembly buffer
 * + receiver + in-progress flag live in the core TU; the §19 exchange reaches
 * them here. The RAM store (when built) stays private to the core. */
extern uint8_t nb_cfg_reasm[NB_CFG_MAX];
extern struct remappr_cfgsync_rx   nb_rx;
extern bool     nb_pulling;
extern uint32_t nb_cfg_version;
extern uint32_t nb_cfg_crc;
extern const struct remappr_node_bus_config_src *nb_cfg_src;

void nb_cfg_refresh_ident(void);
/* An adoption the source finished later (remappr_node_bus_config_adopted). */
void nb_cfg_adopt_done(int rc);
/* §5.5: with a cluster PSK, true only for the (version, crc) the last MAC'd
 * ROSTER_SYNC named; without one, always true (the wire is trusted). */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ROSTER)
bool nb_roster_config_named(uint32_t version, uint32_t crc);
#else
static inline bool nb_roster_config_named(uint32_t version, uint32_t crc)
{
	(void)version;
	(void)crc;
	return true;
}
#endif
void nb_cfg_serve_req(struct nb_port *p, const uint8_t *payload, uint16_t len);
void nb_cfg_on_parent_ident(struct nb_port *p, uint32_t version, uint32_t crc);
void nb_cfg_on_chunk(struct nb_port *p, const uint8_t *payload, uint16_t len);
#endif

/* ---- shared static-inline helpers ---------------------------------------- */

/* The PTP exchange's timestamp (§23): remappr_node_bus_ts_now(). */
static inline uint32_t nb_ts_now(void)
{
	return remappr_node_bus_ts_now();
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
 * config commit, which starves the node_bus thread) is not mistaken for a parent
 * departure once the thread resumes. Called after the node bus's own §19 store
 * commits (load_config + a completed pull); a stall outside this subsystem is
 * announced with remappr_node_bus_set_busy() instead. */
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

/* §5.8 cluster power (node_bus_power.c): the HEARTBEAT power byte we send, a
 * peer's byte received, a peer gone, input from a peer, and the per-loop pass
 * that applies follow + cap to the power service. node_bus thread only. */
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_POWER)
uint8_t nb_power_tx_byte(void);
void nb_power_rx(struct nb_port *p, uint8_t power);
void nb_power_departed(struct nb_port *p);
void nb_power_input(void);
void nb_power_service(void);
#else
static inline void nb_power_departed(struct nb_port *p)
{
	ARG_UNUSED(p);
}
static inline void nb_power_input(void)
{
}
#endif

#endif /* REMAPPR_NODE_BUS_INTERNAL_H_ */
