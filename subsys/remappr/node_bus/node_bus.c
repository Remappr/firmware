/*
 * Remappr node-bus subsystem — drives the pure node_proto wire codec over the
 * devicetree cluster-link ports (remappr,cluster-port, or its older alias
 * remappr,node-bus-port) — architecture plan §11/§12, device model §8.
 *
 * One node_bus thread services every port: it drains async-UART receive bytes
 * into a per-port COBS frame accumulator, deframes via node_proto, applies the
 * forwarding verdict (consume locally on the main / queue onward otherwise),
 * advances the join pipeline to READY, and drains each port's TX queue back out
 * over the UART. Presence is a debounced DETECT GPIO where one exists, or an
 * API-driven virtual line on transports without one (cluster simulator).
 *
 * Framing, forwarding, the join handshake and departure (heartbeat loss or a
 * DETECT drop, rule 21 release synthesis) are real. The join TIME_SYNC step runs
 * a §23 PTP two-way exchange (child-initiated SYNC_REQ/RESP via lib/node_proto
 * timesync), repeated while the link is up. With config sync (§19) a child pulls
 * a newer parent blob on its own (node_bus_config_sync.c) and the parent's join
 * does not wait for it; without it CONFIG_CHECK compares a heartbeat hash.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/logging/log.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/node_election.h>
#include <remappr/node_roster.h>
#include <remappr/node_timesync.h>
#include <remappr/config_sync.h>
#include <remappr/link_profile.h> /* §8 effective link knobs (N6 consumer) */
#if IS_ENABLED(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h> /* §6 live score: the own host link's class */
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS_FORGET)
#include <remappr/peer.h> /* CLUSTER.FORGET drops the peer bond */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h>
#include <remappr/node_uid.h> /* the election UID on cluster images */
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
#include <remappr/app_loop.h>
#endif
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
#include <remappr/config_store.h>
#endif
/* config_blob.h supplies the replicated-config decoders (config-sync), the §N4c
 * fwd_mode constants (position forwarding), and the §6 cluster-PSK length
 * (election/roster MAC); include it for any of the three. */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) || \
	IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || \
	IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
#include <remappr/config_blob.h>
#endif

#include "node_bus_internal.h"

LOG_MODULE_REGISTER(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

BUILD_ASSERT(NB_PORT_COUNT > 0,
	     "CONFIG_REMAPPR_NODE_BUS needs at least one remappr,cluster-port "
	     "(or remappr,node-bus-port)");

/* NB_PORT_COUNT / NB_RX_CHUNK / NB_RX_RING_BYTES / NB_PRESSED_MAX / NB_IS_MAIN /
 * NB_MY_NODE_ID, the nb_direction / nb_child_state enums and struct nb_pressed /
 * struct nb_port are shared with the split TUs — see node_bus_internal.h. */
#define NB_TICK_MS        10

/* The devicetree-fixed half of struct nb_port, kept apart so it stays in flash.
 * A single non-zero initializer on nb_ports[] would put every port's RX/TX
 * buffers (~1 KB each) into .data, costing the same again in flash for an
 * initializer image that is almost all zeros. remappr_node_bus_init() copies
 * these into nb_ports[] before any port is touched. */
struct nb_port_dt {
	const struct remappr_clink_ops *link;
	const struct device *bus;
	struct gpio_dt_spec  detect;
	enum nb_direction    dir;
	const char          *name;
};

/* The "direction" enums order the values downstream(0), upstream(1), auto(2),
 * so the index maps straight to enum nb_direction. */
#define NB_PORT_COMMON(node_id)                                                \
	.detect = GPIO_DT_SPEC_GET_OR(node_id, detect_gpios, {0}),             \
	.dir = (enum nb_direction)DT_ENUM_IDX_OR(node_id, direction, NB_DOWNSTREAM), \
	.name = DT_PROP_OR(node_id, label, DT_NODE_FULL_NAME(node_id)),

/* remappr,node-bus-port: the older binding, always a UART. */
#define NB_PORT_INIT_UART(node_id)                                             \
	{                                                                      \
		.link = &nb_uart_ops,                                          \
		.bus = DEVICE_DT_GET(DT_PHANDLE(node_id, uart)),               \
		NB_PORT_COMMON(node_id)                                        \
	},

/* remappr,cluster-port (§8.2): "uart", or a peer link with no bus device:
 * "esb-peer" (§8.4) or "ble-peer" (§8.5). A port whose direction is auto turns
 * with the node's role (nb_service_direction). */
#define NB_CLINK_IS_ESB(node_id) DT_ENUM_HAS_VALUE(node_id, transport, esb_peer)
#define NB_CLINK_IS_BLE(node_id) DT_ENUM_HAS_VALUE(node_id, transport, ble_peer)
#define NB_CLINK_IS_PEER(node_id) (NB_CLINK_IS_ESB(node_id) || NB_CLINK_IS_BLE(node_id))
#define NB_CLINK_OPS(node_id)                                                  \
	COND_CODE_1(NB_CLINK_IS_ESB(node_id), (&nb_esb_ops),                   \
		    (COND_CODE_1(NB_CLINK_IS_BLE(node_id), (&nb_ble_ops),     \
				 (&nb_uart_ops))))
#define NB_PORT_INIT_CLINK(node_id)                                            \
	{                                                                      \
		.link = NB_CLINK_OPS(node_id),                                 \
		.bus = COND_CODE_1(DT_NODE_HAS_PROP(node_id, bus),            \
				   (DEVICE_DT_GET(DT_PHANDLE(node_id, bus))), \
				   (NULL)),                                    \
		NB_PORT_COMMON(node_id)                                        \
	},

#define NB_CLINK_CHECK(node_id)                                                \
	BUILD_ASSERT(!NB_CLINK_IS_ESB(node_id) ||                              \
		     IS_ENABLED(CONFIG_REMAPPR_CLUSTER_ESB_PEER),              \
		     "transport esb-peer needs CONFIG_REMAPPR_CLUSTER_ESB_PEER"); \
	BUILD_ASSERT(!NB_CLINK_IS_BLE(node_id) ||                              \
		     IS_ENABLED(CONFIG_REMAPPR_CLUSTER_BLE_PEER),              \
		     "transport ble-peer needs CONFIG_REMAPPR_CLUSTER_BLE_PEER"); \
	BUILD_ASSERT(!NB_CLINK_IS_PEER(node_id) ||                             \
		     DT_ENUM_HAS_VALUE(node_id, direction, auto),              \
		     "a peer port's direction is auto (the link's roles follow it)"); \
	BUILD_ASSERT(NB_CLINK_IS_PEER(node_id) || DT_NODE_HAS_PROP(node_id, bus), \
		     "a uart cluster port needs a bus");
DT_FOREACH_STATUS_OKAY(remappr_cluster_port, NB_CLINK_CHECK)

static const struct nb_port_dt nb_port_dt[] = {
	DT_FOREACH_STATUS_OKAY(remappr_node_bus_port, NB_PORT_INIT_UART)
	DT_FOREACH_STATUS_OKAY(remappr_cluster_port, NB_PORT_INIT_CLINK)
};
BUILD_ASSERT(ARRAY_SIZE(nb_port_dt) == NB_PORT_COUNT);

#define NB_PORT_IS_AUTO(node_id) DT_ENUM_HAS_VALUE(node_id, direction, auto) +
/* shortcut: an auto port must be the node's only port, which covers two-member
 * clusters; a relay needs the beacon-ingress rule first (device model §8.2). */
BUILD_ASSERT((DT_FOREACH_STATUS_OKAY(remappr_cluster_port, NB_PORT_IS_AUTO) 0) == 0 ||
	     NB_PORT_COUNT == 1,
	     "direction: auto needs the cluster port to be the node's only port");

/* Defined here (the owning TU); shared with the split TUs via node_bus_internal.h.
 * Zero-initialized (.bss); the devicetree fields arrive from nb_port_dt[] at init. */
struct nb_port nb_ports[NB_PORT_COUNT];

static remappr_node_bus_input_cb nb_sink_cb;
static void                      *nb_sink_user;
static bool                       nb_inited;
/* The upstream-port index is shared with node_bus_rx.c via the header. */
int nb_upstream = -1; /* index of the upstream port */

/* §7 downstream CONTROL-verb handlers: one per verb a node applies locally, plus
 * an optional REMAPPR_PKT_NONE wildcard. Registered at init, read on delivery. */
struct nb_ctrl_handler {
	remappr_node_bus_control_cb cb;
	void    *user;
	uint8_t  type; /* verb to match, or REMAPPR_PKT_NONE for wildcard */
};
/* One slot per handler the built-in services register (hid_state takes two;
 * the cluster relay one),
 * plus CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS for the app's own. */
#define NB_CTRL_HANDLER_SLOTS                                                   \
	(2 * IS_ENABLED(CONFIG_REMAPPR_HID_STATE_SYNC) +                        \
	 IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ROSTER) +                           \
	 IS_ENABLED(CONFIG_REMAPPR_OTA_SVC) +                                   \
	 IS_ENABLED(CONFIG_REMAPPR_HAPTIC_SVC_SYNC) +                           \
	 IS_ENABLED(CONFIG_REMAPPR_OLED) +                                      \
	 IS_ENABLED(CONFIG_REMAPPR_RGB_LED_SYNC) +                              \
	 IS_ENABLED(CONFIG_REMAPPR_CLUSTER_RELAY) +                             \
	 CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS)
static struct nb_ctrl_handler nb_ctrl_handlers[MAX(NB_CTRL_HANDLER_SLOTS, 1)];

/* Fan a delivered (CONSUME/FLOOD) verb out to every matching handler. */
void nb_dispatch_control(const struct remappr_ctrl_header *h,
			 const uint8_t *payload)
{
	for (size_t i = 0; i < ARRAY_SIZE(nb_ctrl_handlers); i++) {
		struct nb_ctrl_handler *hd = &nb_ctrl_handlers[i];

		if (hd->cb != NULL &&
		    (hd->type == REMAPPR_PKT_NONE || hd->type == h->type)) {
			hd->cb(h, payload, hd->user);
		}
	}
}

/* Cluster-wide short-ID allocator (§12). The main owns it so every node's src
 * short-ID is globally unique; relays request ids from it via ROUTE_UPDATE. The
 * src field is one byte on the wire (1..NB_SID_MAX). Each id is recorded against
 * the downstream port it was minted through and handed back when that subtree
 * departs (or a relay releases it), so hot-plug never exhausts the space. The
 * search is round-robin from the last grant, so a just-freed id is not reissued
 * while a stale frame may still carry it, and it skips the main's own node-id: the
 * roster keys the main by node-id and its members by short-id, so the two must not
 * collide. Owned by the node_bus thread (join, routing and departure run there). */
static uint8_t nb_next_short_id = 1U;

static bool nb_sid_owned_by(const struct nb_port *p, uint16_t id)
{
	return (p->sid_owned[id / 32U] & BIT(id % 32U)) != 0U;
}

static bool nb_sid_in_use(uint16_t id)
{
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (nb_sid_owned_by(&nb_ports[i], id)) {
			return true;
		}
	}
	return false;
}

uint16_t nb_alloc_short_id(struct nb_port *via)
{
	for (uint16_t tries = 0U; tries < NB_SID_MAX; tries++) {
		uint16_t id = nb_next_short_id;

		nb_next_short_id = (nb_next_short_id >= NB_SID_MAX) ?
			1U : (uint8_t)(nb_next_short_id + 1U);
		if (id == NB_MY_NODE_ID || nb_sid_in_use(id)) {
			continue;
		}
		via->sid_owned[id / 32U] |= BIT(id % 32U);
		return id;
	}
	return 0U; /* every id is held by a live member */
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
bool nb_fnr_owns(const struct nb_port *p, uint16_t id)
{
	return id <= NB_SID_MAX && nb_sid_owned_by(p, id);
}
#endif

/* Hand one id back: free it, drop it from the roster and forget its mode-A
 * identity (whose departure observer then releases its cluster range). @return
 * true if the roster changed, so a batch of drops floods the table once. */
static bool nb_sid_drop(struct nb_port *via, uint16_t id)
{
	if (id == 0U || id > NB_SID_MAX || !nb_sid_owned_by(via, id)) {
		return false;
	}
	via->sid_owned[id / 32U] &= ~BIT(id % 32U);
	nb_cluster_src_forget((uint8_t)id);
	return nb_roster_drop_member(id);
}

void nb_release_short_id(struct nb_port *via, uint16_t id)
{
	if (nb_sid_drop(via, id)) {
		nb_roster_publish();
	}
}

/* A downstream subtree departed: return every id minted through its port. */
static void nb_release_port_ids(struct nb_port *p)
{
	bool changed = false;

	for (uint16_t w = 0U; w < NB_SID_WORDS; w++) {
		if (p->sid_owned[w] == 0U) {
			continue;
		}
		for (uint16_t b = 0U; b < 32U; b++) {
			changed |= nb_sid_drop(p, (uint16_t)(w * 32U + b));
		}
	}
	if (changed) {
		nb_roster_publish();
	}
}

#if !IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
/* Runtime input-consuming role override, seeded from the config-blob personality
 * role_flags (§29). -1 = unset (fall back to the compile-time
 * CONFIG_REMAPPR_NODE_BUS_MAIN pin), 0 = follower, 1 = coordinator. The blob thus
 * takes precedence over the pin: role_flags > CONFIG_REMAPPR_NODE_BUS_MAIN. Single
 * writer (remappr_node_bus_set_main, from the config-load path) / multi-reader (the
 * node_bus thread via nb_role_is_main); an aligned int8 store is atomic on every
 * Zephyr target and the role changes at most a few times, so no lock is needed.
 * With election enabled the §6 FSM owns the role and this override is compiled out. */
int8_t nb_role_ovr = -1;

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
/* §N5a degrade-only failover state, owned by the node_bus thread. nb_degraded
 * forces the standalone-main role after a coordinator loss (read by
 * nb_role_is_main); nb_rejoin_since debounces the demote back to follower; nb_busy
 * raises the BUSY heartbeat flag around this node's own flash-erase commits so a
 * watcher grants extra grace. The configured role (nb_role_ovr) is left intact
 * under nb_degraded so it is restored on demote. */
bool            nb_degraded;
static uint32_t nb_rejoin_since;
static bool     nb_busy;
#endif
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
/* §6 cluster PSK (TBL_CLUSTER_SEC, N5b): authenticates the election/roster
 * control plane (HMAC-SHA256). Provisioned at config load, consumed by the
 * election MAC layer; the HELLO builder advertises CAP_ELECT_MAC when present.
 * Absent (present=false) => the cluster runs unauthenticated and the wire stays
 * byte-identical to a pre-N5b build. Kept OUTSIDE the POSITION_FWD gate below so
 * an election-only build (no mode-A forwarding) still carries it. */
static uint8_t nb_cluster_psk[REMAPPR_CLUSTER_PSK_LEN];
static bool nb_cluster_psk_present;
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A: the config-blob personality fwd_mode selects resolved-HID (mode B)
 * vs raw-position (mode A) forwarding. A mode-A node advertises
 * REMAPPR_NODE_CAP_POSITION so each hop negotiates position semantics; the default
 * RESOLVED keeps the link mode B. Set once at config load, read by the node_bus
 * thread when it builds a HELLO — a single aligned-byte store, lock-free. */
static uint8_t nb_fwd_mode =
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FWD_PHYSICAL_BOOT)
	/* Bench shortcut (§N4c HW validation): boot straight into mode-A so a
	 * follower advertises CAP_POSITION with no pushed blob. A config-blob load
	 * still overrides this via remappr_node_bus_set_fwd_mode(). */
	REMAPPR_FWD_MODE_PHYSICAL;
#else
	REMAPPR_FWD_MODE_RESOLVED;
#endif

/* §6 (N5b) promote->mode-B: true when this node holds a RESOLVABLE whole-cluster
 * map (a designated mode-A coordinator does — set from kb_apply_cluster; a
 * follower just promoted to main by election does NOT). A mode-A main that lacks
 * it must retract CAP_POSITION, else its followers forward raw positions it
 * cannot place (dead keys) until the app re-pushes a cluster map. */
static bool nb_cluster_resolvable;

/* Effective forwarding mode: the configured mode, except a main advertising
 * position semantics with no resolvable cluster map is forced to mode B so it
 * stops advertising the position capability. A follower (never main) and a
 * mapped coordinator are unaffected. */
static uint8_t nb_fwd_mode_effective(void)
{
	if (nb_fwd_mode == REMAPPR_FWD_MODE_PHYSICAL && nb_role_is_main() &&
	    !nb_cluster_resolvable) {
		return REMAPPR_FWD_MODE_RESOLVED;
	}
	return nb_fwd_mode;
}

/* CAP_POSITION says different things per direction. Downstream it tells
 * children "I can resolve raw positions", which a main with no cluster map
 * cannot (nb_fwd_mode_effective). Upstream it tells the parent "I forward raw
 * positions", which is the configured mode: a follower that degraded to
 * standalone-main answers its returning parent's HELLO while still main, and
 * forwards positions again once it demotes. Dropping the cap there kept the
 * parent from learning its UID, so on HW its positions were then read as HID
 * usages. */
static bool nb_hello_position_cap(const struct nb_port *p)
{
	uint8_t mode = (p->dir == NB_UPSTREAM) ? nb_fwd_mode : nb_fwd_mode_effective();

	return mode == REMAPPR_FWD_MODE_PHYSICAL;
}

/* §N4c mode-A coordinator dispatch (short-id -> UID). A raw INPUT_EVENT carries
 * only the source short-id (ev->src); the cluster map (TBL_CLUSTER) is keyed by
 * hardware UID, and short-ids are minted dynamically at join, so they are not in
 * the map. The main therefore records each mode-A node's (short-id -> UID) as it
 * grants the id and answers the RX resolve path here, without carrying the UID on
 * every 6-byte input record. Learned at the DIRECT main-side HELLO grant, where
 * the child's HELLO (with UID) is in hand; a relayed descendant's UID never
 * reaches the main (the ROUTE_UPDATE request carries none), so its events resolve
 * NO_NODE and drop — unless the relay re-states it upstream (NODE_DESCRIPTOR).
 * Owned by the node_bus thread: learn (join), read (RX) and forget (departure,
 * via the short-id release) all run there, so no lock. A slot is keyed by short-id
 * but upserted by UID, so a node that rejoins under a new id reuses its slot. */
struct nb_cluster_src {
	uint8_t src;                          /* granted short-id, 0 = empty */
	uint8_t uid_len;
	uint8_t uid[REMAPPR_CLUSTER_UID_MAX];
	/* §N4c self-describing join: what the node said about itself in its HELLO.
	 * has_geom is false for a peer whose firmware predates the geometry tail —
	 * the coordinator then has only the static map to place it by. */
	bool     has_geom;
	uint8_t  rows;
	uint8_t  cols;
	uint16_t encoder_count;
	uint16_t pointer_count;
	/* Slider cluster proposal A2: its HELLO slider tail (0 without one). */
	uint8_t  slider_count;
};

#define NB_CLUSTER_SRC_MAX 16 /* a cluster is a handful of boards (roster-bounded) */
static struct nb_cluster_src nb_cluster_srcs[NB_CLUSTER_SRC_MAX];

/* §N4c self-describing join: what THIS node declares about itself in every HELLO
 * (remappr_node_bus_set_geometry, from the boot path's devicetree dimensions).
 * Left undeclared until the app sets it, so a build that never calls the setter
 * emits exactly the HELLO it emitted before. */
static struct {
	bool     declared;
	uint8_t  rows;
	uint8_t  cols;
	uint16_t encoder_count;
	uint16_t pointer_count;
	uint8_t  slider_count; /* advertised (CAP_SLIDERS) when non-zero */
} nb_own_geom;

static void nb_cluster_src_reset(void)
{
	memset(nb_cluster_srcs, 0, sizeof(nb_cluster_srcs));
}

/* §N4c departure observer: a coordinator releasing a departed follower's cluster
 * range (see remappr_node_bus_set_departed_cb). */
static remappr_node_bus_departed_cb nb_departed_cb;
static void *nb_departed_user;

/* Forget a departed child and tell the app whose range just freed up. Called on
 * the main side when a READY downstream port times out. A node that never
 * advertised mode-A identity has no slot and no observer call. */
void nb_cluster_src_forget(uint8_t src)
{
	if (src == 0U) {
		return;
	}
	for (int i = 0; i < NB_CLUSTER_SRC_MAX; i++) {
		struct nb_cluster_src *s = &nb_cluster_srcs[i];

		if (s->src != src) {
			continue;
		}
		if (nb_departed_cb != NULL && s->uid_len > 0U) {
			nb_departed_cb(s->uid, s->uid_len, nb_departed_user);
		}
		memset(s, 0, sizeof(*s));
		return;
	}
}

void nb_cluster_src_learn(uint8_t src, const struct remappr_hello *hello)
{
	if (src == 0U || hello == NULL || hello->uid_len == 0U ||
	    hello->uid_len > REMAPPR_CLUSTER_UID_MAX) {
		return; /* nothing to key on / malformed */
	}

	/* Upsert: the slot already holding this src or this UID (a node that
	 * rejoined under a new id) updates in place, else the first empty slot takes
	 * it. A full table drops the newcomer — a bounded cluster, like the roster. */
	struct nb_cluster_src *slot = NULL;
	struct nb_cluster_src *empty = NULL;

	for (int i = 0; i < NB_CLUSTER_SRC_MAX; i++) {
		struct nb_cluster_src *s = &nb_cluster_srcs[i];

		if (s->src == 0U) {
			if (empty == NULL) {
				empty = s;
			}
			continue;
		}
		if (s->src == src ||
		    (s->uid_len == hello->uid_len &&
		     memcmp(s->uid, hello->uid, hello->uid_len) == 0)) {
			slot = s;
			break;
		}
	}
	if (slot == NULL) {
		slot = empty;
	}
	if (slot == NULL) {
		return;
	}
	slot->src = src;
	slot->uid_len = hello->uid_len;
	memcpy(slot->uid, hello->uid, hello->uid_len);
	slot->has_geom      = hello->has_geometry;
	slot->rows          = hello->rows;
	slot->cols          = hello->cols;
	slot->encoder_count = hello->encoder_count;
	slot->pointer_count = hello->pointer_count;
	slot->slider_count  = hello->has_sliders ? hello->slider_count : 0U;
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
/* Single per-node election FSM (§6). Driven from the node_bus thread: links up
 * when a port is present, campaigns once stable, and maps actions to flooded
 * CONTROL sends. Beacons (ROLE_ANNOUNCE) double as the liveness heartbeat. Owned
 * here; the §6 control-plane (node_bus_election.c) reaches it via the header. */
struct remappr_election        nb_elect;
struct remappr_election_config nb_elect_cfg;
bool                           nb_elect_link_seen; /* link_up reported once */

/* N6: a config-blob link profile (§8) overrides the Kconfig election cadence.
 * Default-equivalence is structural — kb_apply_link_profile applies a profile
 * ONLY when the blob carries TBL_LINK_PROFILE, so a blob without it leaves the
 * Kconfig-seeded cadence (whatever the build set) untouched; the balanced
 * profile mirrors the documented Kconfig defaults (asserted in tests). */

/* Latched effective profile — kb_apply_link_profile runs before init (like the
 * config role), so the pending flag gates a one-time overlay at init; a call
 * after init re-seeds the live cadence directly. */
static struct remappr_link_profile nb_link_profile;
static bool                        nb_link_profile_pending;

/* Overlay the profile's election cadence onto the live FSM config. */
static void nb_elect_apply_profile(void)
{
	nb_elect_cfg.t_elect_ms = nb_link_profile.t_elect_ms;
	nb_elect_cfg.heartbeat_ms = nb_link_profile.elect_heartbeat_ms;
	nb_elect_cfg.heartbeat_miss_limit = nb_link_profile.elect_miss_limit;
	nb_elect_cfg.candidacy_stable_ms = nb_link_profile.candidacy_stable_ms;
	nb_elect_cfg.demotion_delay_ms = nb_link_profile.demotion_delay_ms;
	nb_elect_cfg.handover_min_interval_ms =
		nb_link_profile.handover_min_interval_ms;
}

/* §6 N5b-5: the config-blob role (kb_apply_role -> remappr_node_bus_set_main)
 * seeds the election starting score. -1 = unset (keep the Kconfig transport-class
 * seed), 0 = follower, 1 = coordinator. Latched here because kb_apply_role runs
 * before remappr_node_bus_init; both the init seed and a post-init live re-seed
 * read it. Single writer (set_main) / read on the node_bus init + campaign path;
 * an aligned int8 store is atomic on every Zephyr target. */
static int8_t                  nb_elect_seed_role = -1;

/* §6 live score: unless the config blob pinned the role, a half ranks by its
 * own host link that is up now (the Kconfig class is the floor), so the half
 * the host reaches wins the election (D6 BLE HIL F8). */
void nb_elect_refresh_class(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_HOST_LINK)
	if (nb_elect_seed_role < 0) {
		nb_elect_cfg.self.transport_class =
			MAX((uint8_t)CONFIG_REMAPPR_NODE_BUS_TRANSPORT_CLASS,
			    remappr_host_link_own_class());
	}
#endif
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
/* Cluster config replication (§19, §5.5). HEARTBEAT advertises the active
 * config's (version, crc32); a node with an older/diverged config pulls the
 * parent's blob via CONFIG_SYNC chunks into one reassembly buffer and hands it
 * to the config source (nb_cfg_src): the image's own store (device_config), or
 * the RAM store below when the image has none. One pull at a time per node.
 * NB_CFG_MAX lives in node_bus_internal.h. */

uint8_t nb_cfg_reasm[NB_CFG_MAX];   /* puller reassembly buffer */
struct remappr_cfgsync_rx   nb_rx;  /* puller receiver */
bool     nb_pulling;                /* a pull is in progress */
uint32_t nb_cfg_version;            /* our active config version (0 = none) */
uint32_t nb_cfg_crc;                /* our active config crc32 */
const struct remappr_node_bus_config_src *nb_cfg_src;

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE)
/* The RAM-backed dual-slot store an image without a config store replicates
 * into (cluster_sim, tests): slots + scratch + flash backend, private here. */
static uint8_t nb_cfg_ram[REMAPPR_CONFIG_SLOTS][NB_CFG_MAX];
static uint8_t nb_cfg_scratch[NB_CFG_MAX];
static struct remappr_config_store nb_store;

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

static int nb_ram_active(const uint8_t **blob, size_t *len)
{
	return remappr_config_store_active(&nb_store, blob, len) == REMAPPR_STORE_OK
		       ? 0 : -ENOENT;
}

/* Stage + commit into the RAM store, then advertise the new identity. */
static int nb_ram_adopt(const uint8_t *blob, size_t len)
{
	if (len > remappr_config_store_capacity(&nb_store)) {
		return -REMAPPR_CLUSTER_REFUSE_SIZE;
	}

	int rc = remappr_config_store_stage_begin(&nb_store);

	if (rc == REMAPPR_STORE_OK) {
		rc = remappr_config_store_stage_write(&nb_store, blob, len);
	}
	if (rc == REMAPPR_STORE_OK) {
		rc = remappr_config_store_commit(&nb_store);
	}
	if (rc != REMAPPR_STORE_OK) {
		(void)remappr_config_store_rollback(&nb_store);
		return -REMAPPR_CLUSTER_REFUSE_STORE;
	}
	nb_cfg_refresh_ident();
	return 0;
}

static const struct remappr_node_bus_config_src nb_ram_src = {
	.active = nb_ram_active,
	.adopt = nb_ram_adopt,
};
#endif

void remappr_node_bus_set_config_src(const struct remappr_node_bus_config_src *src)
{
	nb_cfg_src = src;
}

/* Adopt (version, crc) as ours: seed each port's join compare hash so a matching
 * child reaches READY, and tell the cluster (a coordinator's roster names it). */
static void nb_cfg_set_ident(uint32_t version, uint32_t crc)
{
	const uint8_t *blob;
	size_t blob_len;

	/* F7: the identity is the CRC with the cluster key blanked, so members that
	 * each hold their own key still name the same config. No key: the header
	 * CRC, as before. */
	if (crc != 0U && nb_cfg_src != NULL && nb_cfg_src->active(&blob, &blob_len) == 0 &&
	    blob_len >= REMAPPR_BLOB_HEADER_LEN && sys_get_le32(&blob[16]) == crc) {
		crc = remappr_config_key_view_crc(blob, blob_len);
	}
	const bool changed = version != nb_cfg_version || crc != nb_cfg_crc;

	nb_cfg_version = version;
	nb_cfg_crc = crc;
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		nb_ports[i].join_cfg.local_config_hash = crc;
	}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	/* §6 score criterion 3: a node holding a valid replicated config is the
	 * better main. Live — the FSM reads its config through a pointer. */
	nb_elect_cfg.self.config_crc_valid = (version != 0U);
#endif
	if (changed && nb_inited) {
		nb_roster_publish(); /* §5.5: the MAC'd roster names the new config */
	}
}

/* Refresh our advertised (version, crc) from the source's active blob. Shared
 * with the §19 exchange (node_bus_internal.h). */
void nb_cfg_refresh_ident(void)
{
	const uint8_t *buf;
	size_t len;
	struct remappr_blob_header hdr;

	if (nb_cfg_src != NULL && nb_cfg_src->active(&buf, &len) == 0 &&
	    remappr_blob_validate(buf, len, &hdr) == REMAPPR_CONFIG_OK) {
		nb_cfg_set_ident(hdr.config_version, hdr.crc32);
		return;
	}
	nb_cfg_set_ident(0U, 0U);
}

/* Identity and adoption results posted by other threads, applied here. */
static atomic_t nb_cfg_changed_req;
static atomic_t nb_cfg_new_version;
static atomic_t nb_cfg_new_crc;
static atomic_t nb_cfg_adopted_req;
static atomic_t nb_cfg_adopted_rc;
#endif /* CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC */

K_SEM_DEFINE(nb_wake, 0, 1);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
/* Set by remappr_node_bus_request_rehello() on any thread, consumed here. */
static atomic_t nb_rehello_req;
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)
/* Set by remappr_node_bus_request_rekey() on any thread, consumed here. */
static atomic_t nb_rekey_req;
#endif
#if NB_FORGET
/* CLUSTER.FORGET: BIT(16) | short-id from any thread, cleared by this thread
 * once the bond is dropped, so one forget runs at a time. */
static atomic_t nb_forget_req;
#endif
static K_THREAD_STACK_DEFINE(nb_stack, CONFIG_REMAPPR_NODE_BUS_THREAD_STACK_SIZE);
static struct k_thread nb_thread;

/* ---- small helpers ------------------------------------------------------- */

static inline uint32_t nb_now(void)
{
	return k_uptime_get_32();
}

/* nb_ts_now() (§23 PTP timestamp) and nb_role_is_main() are shared static-inline
 * helpers — see node_bus_internal.h. */

void nb_deliver(const struct remappr_input_event *ev)
{
	if (nb_sink_cb != NULL) {
		nb_sink_cb(ev, nb_sink_user);
	}
}

/* Consumer and system-control records are full-state: input_id is the one usage
 * the source holds, 0 when it holds none. */
static inline bool nb_kind_is_full_state(uint8_t kind)
{
	return kind == REMAPPR_INPUT_CONSUMER || kind == REMAPPR_INPUT_SYSCTRL;
}

bool nb_track_press(struct nb_port *p, const struct remappr_input_event *ev)
{
	/* A detent's `pressed` is its direction, a slider move or an axis value
	 * is absolute and motion or scroll is relative: none of them holds
	 * anything a departure could release. */
	const uint32_t unheld = BIT(REMAPPR_INPUT_ENCODER) | BIT(REMAPPR_INPUT_SLIDER) |
				BIT(REMAPPR_INPUT_MOTION) | BIT(REMAPPR_INPUT_SCROLL) |
				BIT(REMAPPR_INPUT_AXIS);

	if ((unheld & BIT(ev->kind)) != 0U) {
		return true;
	}

	const bool full_state = nb_kind_is_full_state(ev->kind);
	const bool held = full_state ? (ev->input_id != 0U) : ev->pressed;

	for (uint8_t i = 0; i < p->pressed_count; i++) {
		struct nb_pressed *e = &p->pressed[i];

		if (e->kind != ev->kind || e->src != ev->src ||
		    (!full_state && e->input_id != ev->input_id)) {
			continue;
		}
		if (held) {
			e->input_id = ev->input_id; /* a full-state usage may change */
		} else {
			*e = p->pressed[--p->pressed_count];
		}
		return true;
	}
	if (!held) {
		return true;
	}
	if (p->pressed_count >= NB_PRESSED_MAX) {
		LOG_WRN("%s: %u keys held, press from src %u dropped", p->name,
			p->pressed_count, ev->src);
		return false;
	}
	p->pressed[p->pressed_count++] = (struct nb_pressed){
		.kind = ev->kind,
		.src = ev->src,
		.input_id = ev->input_id,
	};
	return true;
}

/* The release of a tracked entry; a full-state kind releases by sending 0. */
static struct remappr_input_event nb_release_of(const struct nb_pressed *e)
{
	return (struct remappr_input_event){
		.kind = e->kind,
		.pressed = false,
		.src = e->src,
		.input_id = nb_kind_is_full_state(e->kind) ? 0U : e->input_id,
	};
}

/* Emit a release for every key still down through this port to the LOCAL sink,
 * then forget them (rule 21: a departed subtree leaves no stuck keys). The §6
 * release-all calls this directly — a demoting main releases to its own host.
 * Shared (node_bus_internal.h). */
void nb_synthesize_releases(struct nb_port *p)
{
	for (uint8_t i = 0; i < p->pressed_count; i++) {
		struct remappr_input_event rel = nb_release_of(&p->pressed[i]);

		nb_deliver(&rel);
	}
	p->pressed_count = 0;
}

static int nb_frame_control(uint8_t type, uint16_t dst, const uint8_t *payload,
			    uint16_t len, uint8_t *frame, size_t cap);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
/* §5.2 loss-repair: this node's forwarded held-KEY set toward the single upstream
 * link — the source of the periodic STATE_SNAPSHOT. Both forward paths write it:
 * the node_bus thread (relayed rx) and the caller of remappr_node_bus_submit_input
 * (the engine thread). Every access holds the upstream port's tx_lock, together
 * with the queue push it describes, so the snapshot matches the FIFO around it.
 * This node's own keys have src 0 here: its short-id may change while one is down
 * (a coordinator that restarts), and the release must still find it. */
static struct {
	struct nb_pressed held[NB_PRESSED_MAX];
	uint8_t count;
} nb_fwd;
static uint32_t nb_last_refresh_ms;

/* Caller holds nb_ports[nb_upstream].tx_lock. */
static void nb_fwd_track(const struct remappr_input_event *ev)
{
	uint8_t src = ev->src;
	uint8_t i;

	if (ev->kind != REMAPPR_INPUT_KEY) {
		return; /* keys are the stuck-key concern; consumer/pointer self-clear */
	}
	if (src == nb_ports[nb_upstream].my_short_id) {
		src = 0U;
	}
	for (i = 0U; i < nb_fwd.count; i++) {
		if (nb_fwd.held[i].src == src && nb_fwd.held[i].input_id == ev->input_id) {
			if (!ev->pressed) {
				nb_fwd.held[i] = nb_fwd.held[--nb_fwd.count];
			}
			return;
		}
	}
	if (ev->pressed && i < NB_PRESSED_MAX) {
		nb_fwd.held[i].src = src;
		nb_fwd.held[i].input_id = ev->input_id;
		nb_fwd.count++;
	}
}

void remappr_node_bus_forget_held(void)
{
	/* One store, and every change to the set runs with interrupts off (tx_lock). */
	nb_fwd.count = 0U;
}

/* True if (src,input_id) is among the snapshot's @p count entries. */
static bool nb_snapshot_has(const uint8_t *payload, uint8_t count,
			    uint8_t src, uint16_t input_id)
{
	for (uint8_t i = 0; i < count; i++) {
		const uint8_t *e = &payload[1 + (size_t)i * NB_SNAPSHOT_ENTRY_WIRE];

		if (e[0] == src &&
		    ((uint16_t)e[1] | ((uint16_t)e[2] << 8)) == input_id) {
			return true;
		}
	}
	return false;
}

void nb_reconcile_snapshot(struct nb_port *p, const uint8_t *payload, uint16_t len)
{
	/* Only the input-consuming coordinator keeps a pressed tracker to repair. */
	if (!nb_role_is_main() || len < 1U) {
		return;
	}

	uint8_t count = payload[0];

	if (count > NB_PRESSED_MAX ||
	    len != (uint16_t)(1U + (uint16_t)count * NB_SNAPSHOT_ENTRY_WIRE)) {
		LOG_DBG("%s: malformed snapshot (len %u count %u)", p->name, len, count);
		return;
	}

	/* Lost press: the child holds a key the coordinator never saw go down. */
	for (uint8_t i = 0; i < count; i++) {
		const uint8_t *e = &payload[1 + (size_t)i * NB_SNAPSHOT_ENTRY_WIRE];
		struct remappr_input_event ev = {
			.kind = REMAPPR_INPUT_KEY,
			.pressed = true,
			.src = e[0],
			.input_id = (uint16_t)e[1] | ((uint16_t)e[2] << 8),
		};
		bool held = false;

		for (uint8_t j = 0; j < p->pressed_count; j++) {
			if (p->pressed[j].kind == REMAPPR_INPUT_KEY &&
			    p->pressed[j].src == ev.src &&
			    p->pressed[j].input_id == ev.input_id) {
				held = true;
				break;
			}
		}
		if (!held) {
			LOG_DBG("%s: snapshot repairs lost press src %u id 0x%04x",
				p->name, ev.src, ev.input_id);
			if (nb_track_press(p, &ev)) {
				nb_deliver(&ev);
			}
		}
	}

	/* Lost release: the coordinator still holds a KEY on this port that the
	 * child's snapshot no longer lists — a stuck key. Swap-remove untracks, so
	 * recheck the same index after a release. */
	for (uint8_t j = 0; j < p->pressed_count;) {
		if (p->pressed[j].kind != REMAPPR_INPUT_KEY ||
		    nb_snapshot_has(payload, count, p->pressed[j].src,
				    p->pressed[j].input_id)) {
			j++;
			continue;
		}

		struct remappr_input_event rel = {
			.kind = REMAPPR_INPUT_KEY,
			.pressed = false,
			.src = p->pressed[j].src,
			.input_id = p->pressed[j].input_id,
		};

		LOG_DBG("%s: snapshot repairs stuck key src %u id 0x%04x",
			p->name, rel.src, rel.input_id);
		nb_deliver(&rel);
		p->pressed[j] = p->pressed[--p->pressed_count];
	}
}

/* @p p is the upstream port (nb_service_input_refresh checks), whose tx_lock also
 * guards nb_fwd: copy the set and queue its frame in one critical section, so
 * no key edge can slip between the snapshot and its place in the FIFO. */
static void nb_send_input_snapshot(struct nb_port *p)
{
	uint8_t payload[1U + NB_PRESSED_MAX * NB_SNAPSHOT_ENTRY_WIRE];
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int rc = REMAPPR_NP_EINVAL;

	K_SPINLOCK(&p->tx_lock) {
		int n;

		payload[0] = nb_fwd.count;
		for (uint8_t i = 0; i < nb_fwd.count; i++) {
			uint8_t *e = &payload[1 + (size_t)i * NB_SNAPSHOT_ENTRY_WIRE];

			e[0] = (nb_fwd.held[i].src != 0U) ? nb_fwd.held[i].src
							  : (uint8_t)p->my_short_id;
			e[1] = (uint8_t)nb_fwd.held[i].input_id;
			e[2] = (uint8_t)(nb_fwd.held[i].input_id >> 8);
		}
		n = nb_frame_control(REMAPPR_PKT_STATE_SNAPSHOT, REMAPPR_CTRL_BROADCAST,
				     payload, (uint16_t)(1U + (uint16_t)nb_fwd.count *
							 NB_SNAPSHOT_ENTRY_WIRE),
				     frame, sizeof(frame));
		if (n > 0) {
			rc = remappr_tx_queue_push(&p->txq, frame, (uint16_t)n,
						   REMAPPR_TX_CONTROL);
		}
	}
	if (rc != REMAPPR_NP_OK) {
		LOG_DBG("%s: snapshot not queued (%d)", p->name, rc);
	}
	k_sem_give(&nb_wake);
}

/* Re-advertise our forwarded held-key set on a READY upstream whose peer also
 * negotiated the capability. Cadence-limited; an empty set is still sent so the
 * coordinator can clear a key we no longer hold. */
static void nb_service_input_refresh(struct nb_port *p, uint32_t now)
{
	if (p->dir != NB_UPSTREAM || !p->ready ||
	    !(p->peer_caps & REMAPPR_NODE_CAP_INPUT_REFRESH)) {
		return;
	}
	if ((now - nb_last_refresh_ms) < CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH_MS) {
		return;
	}
	nb_last_refresh_ms = now;
	nb_send_input_snapshot(p);
}
#endif /* CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH */

/* ---- TX path ------------------------------------------------------------- */

/* Only the node_bus thread kicks, so tx_active is refilled by one thread, and only
 * once the UART callback has dropped tx_busy. */
static void nb_kick_tx(struct nb_port *p)
{
	int n = 0;

	K_SPINLOCK(&p->tx_lock) {
		if (!p->tx_busy && remappr_tx_queue_count(&p->txq) != 0U) {
			n = remappr_tx_queue_pop(&p->txq, p->tx_active,
						 sizeof(p->tx_active), NULL);
			p->tx_busy = (n > 0);
		}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
		else if (!p->tx_busy) {
			n = nb_fnr_take(p, p->tx_active, sizeof(p->tx_active));
			p->tx_busy = (n > 0);
		}
#endif
	}
	if (n <= 0) {
		return;
	}
	/* Outside the lock: a backend may report completion from inside the start. */
	if (p->link->tx_start(p, (size_t)n) != 0) {
		K_SPINLOCK(&p->tx_lock) {
			p->tx_busy = false; /* driver refused — retry next tick */
		}
	}
}

int nb_enqueue(struct nb_port *p, const uint8_t *frame, uint16_t len,
	       enum remappr_tx_class cls)
{
	int rc = REMAPPR_NP_EINVAL;

	K_SPINLOCK(&p->tx_lock) {
		rc = remappr_tx_queue_push(&p->txq, frame, len, cls);
	}
	if (rc == REMAPPR_NP_EFULL) {
		LOG_WRN("%s: CONTROL TX queue full — frame dropped", p->name);
	} else if (rc != REMAPPR_NP_OK) {
		LOG_WRN("%s: TX enqueue failed (%d)", p->name, rc);
	}
	k_sem_give(&nb_wake);
	return rc;
}

/* Build one CONTROL frame originated by this node into @p frame. */
static int nb_frame_control(uint8_t type, uint16_t dst, const uint8_t *payload,
			    uint16_t len, uint8_t *frame, size_t cap)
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

	return remappr_ctrl_frame(&h, payload, frame, cap);
}

int nb_send_control(struct nb_port *p, uint8_t type, uint16_t dst,
		    const uint8_t *payload, uint16_t len)
{
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int n = nb_frame_control(type, dst, payload, len, frame, sizeof(frame));

	if (n <= 0) {
		LOG_ERR("%s: control frame build failed (%d)", p->name, n);
		return (n < 0) ? n : REMAPPR_NP_EINVAL;
	}
	return nb_enqueue(p, frame, (uint16_t)n, REMAPPR_TX_CONTROL);
}

int nb_forward_upstream(const struct remappr_input_event *ev)
{
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
	struct nb_port *up;
	int n, rc = REMAPPR_NP_EINVAL;

	if (nb_upstream < 0) {
		return -ENODEV;
	}
	n = remappr_input_event_frame(ev, frame, sizeof(frame));
	if (n <= 0) {
		return (n < 0) ? n : REMAPPR_NP_EINVAL;
	}
	up = &nb_ports[nb_upstream];
	K_SPINLOCK(&up->tx_lock) {
		rc = remappr_tx_queue_push(&up->txq, frame, (uint16_t)n,
					   REMAPPR_TX_INPUT);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
		nb_fwd_track(ev); /* §5.2: remember what we forwarded */
#endif
	}
	k_sem_give(&nb_wake);
	return rc;
}

/* A downstream subtree departed: release every key still down through it — to
 * the local sink on the input-consuming main, or forwarded upstream on a relay,
 * where the main saw those presses arrive through us (rule 21 across hops). */
static void nb_port_release_held(struct nb_port *p)
{
	if (nb_role_is_main()) {
		nb_synthesize_releases(p);
		return;
	}
	for (uint8_t i = 0; i < p->pressed_count; i++) {
		struct remappr_input_event rel = nb_release_of(&p->pressed[i]);

		(void)nb_forward_upstream(&rel);
	}
	p->pressed_count = 0;
}

void nb_send_hello(struct nb_port *p)
{
	const uint8_t uid[4] = {
		(uint8_t)(NB_MY_NODE_ID & 0xFF), (uint8_t)(NB_MY_NODE_ID >> 8),
		0xAA, 0x55,
	};
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		/* §N4b-2: advertise the HEARTBEAT role/term status tail so a peer
		 * gates its tail parse on the bit, not on payload length. */
		.caps = REMAPPR_NODE_CAP_ROLE_STATUS
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
			| REMAPPR_NODE_CAP_INPUT_REFRESH /* §5.2 loss-repair */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
			/* §N4c mode-A: advertise position semantics only when the
			 * config blob selected physical forwarding AND (§6 N5b, on a
			 * downstream port) this node can resolve the cluster as main. */
			| (nb_hello_position_cap(p) ? REMAPPR_NODE_CAP_POSITION : 0U)
			/* §N4c self-describing join: advertise our own geometry so a
			 * coordinator can place us without a static map entry. */
			| (nb_own_geom.declared ? REMAPPR_NODE_CAP_GEOMETRY : 0U)
			/* Slider cluster proposal A2: our sliders, so a coordinator
			 * can place them and take our slider moves. */
			| ((nb_own_geom.slider_count != 0U) ? REMAPPR_NODE_CAP_SLIDERS : 0U)
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECT_MAC)
			/* §6 N5b: advertise the election-MAC capability when a cluster
			 * PSK is provisioned (enforcement keys off the local PSK). */
			| (nb_cluster_psk_present ? REMAPPR_NODE_CAP_ELECT_MAC : 0U)
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
			/* §8 N6: this node can renegotiate the USART baud at runtime. */
			| REMAPPR_NODE_CAP_BAUD_SWITCH
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_POWER)
			/* §5.8: the HEARTBEAT power byte. */
			| REMAPPR_NODE_CAP_POWER_LEVEL
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_MOTION)
			/* D5 ruling 6: this node takes a member's MOTION / SCROLL. */
			| REMAPPR_NODE_CAP_MOTION
#endif
			,
		.port_count = NB_PORT_COUNT,
		.max_baud = 1000000,
		.uid_len = sizeof(uid),
	};
	uint8_t payload[REMAPPR_HELLO_WIRE_MAX];
	int n;

	memcpy(hello.uid, uid, sizeof(uid));
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	/* §9.4 the real UID, and the §9.3 cluster + side tails. */
	remappr_cluster_hello_fill(&hello);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	hello.has_geometry  = nb_own_geom.declared;
	hello.rows          = nb_own_geom.rows;
	hello.cols          = nb_own_geom.cols;
	hello.encoder_count = nb_own_geom.encoder_count;
	hello.pointer_count = nb_own_geom.pointer_count;
	hello.has_sliders   = nb_own_geom.slider_count != 0U;
	hello.slider_count  = nb_own_geom.slider_count;
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
	/* Advertise the negotiable ceiling (the firmware-owned USART_BAUD knob max),
	 * not the hardcoded default, so a peer knows how high a switch may go. */
	{
		struct remappr_link_profile_limit lim;

		if (remappr_link_profile_limit(REMAPPR_LPK_USART_BAUD, &lim) ==
		    REMAPPR_LINK_PROFILE_OK) {
			hello.max_baud = lim.max;
		}
	}
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	nb_fnr_hello_fill(p, &hello);
#endif
	n = remappr_hello_encode(&hello, payload, sizeof(payload));
	if (n > 0) {
		nb_send_control(p, REMAPPR_PKT_HELLO, REMAPPR_CTRL_BROADCAST,
				payload, (uint16_t)n);
	}
}

/* §5.2 side tail, cluster images only. */
#define NB_HB_SIDE_LEN (IS_ENABLED(CONFIG_REMAPPR_CLUSTER) ? REMAPPR_NODE_HB_SIDE_LEN : 0U)

static void nb_send_heartbeat(struct nb_port *p)
{
	uint8_t payload[NB_HB_BASE_LEN + REMAPPR_NODE_HB_STATUS_TAIL_LEN +
			REMAPPR_NODE_HB_POWER_LEN + NB_HB_SIDE_LEN];
	size_t len = NB_HB_BASE_LEN + REMAPPR_NODE_HB_STATUS_TAIL_LEN;

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	/* Advertise our active config identity (§19): version then crc32 (LE). */
	payload[0] = (uint8_t)nb_cfg_version;
	payload[1] = (uint8_t)(nb_cfg_version >> 8);
	payload[2] = (uint8_t)(nb_cfg_version >> 16);
	payload[3] = (uint8_t)(nb_cfg_version >> 24);
	payload[4] = (uint8_t)nb_cfg_crc;
	payload[5] = (uint8_t)(nb_cfg_crc >> 8);
	payload[6] = (uint8_t)(nb_cfg_crc >> 16);
	payload[7] = (uint8_t)(nb_cfg_crc >> 24);
#else
	uint32_t hash = p->join_cfg.local_config_hash;

	payload[0] = (uint8_t)hash;
	payload[1] = (uint8_t)(hash >> 8);
	payload[2] = (uint8_t)(hash >> 16);
	payload[3] = (uint8_t)(hash >> 24);
#endif

	/* §N4b-2 status tail (a reader gates on the sender's ROLE_STATUS cap): the
	 * real input-consuming role now; term + flags stay reserved (0) until the
	 * election FSM and the degrade hold-off populate them (N5). */
	payload[NB_HB_BASE_LEN + 0U] = nb_role_is_main() ? 1U : 0U;
	payload[NB_HB_BASE_LEN + 1U] = 0U; /* term, LE low  */
	payload[NB_HB_BASE_LEN + 2U] = 0U; /* term, LE high */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	/* §N5a: BUSY announces a planned stall (flash-erase COMMIT / sleep) so a
	 * watcher grants extra grace before declaring departure. term stays
	 * reserved (0) until the election FSM populates it. */
	payload[NB_HB_BASE_LEN + 3U] = nb_busy ? REMAPPR_NODE_HB_FLAG_BUSY : 0U;
#else
	payload[NB_HB_BASE_LEN + 3U] = 0U; /* flags */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	payload[NB_HB_BASE_LEN + 3U] |= nb_fnr_heartbeat_flags(p);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_POWER)
	payload[len++] = nb_power_tx_byte(); /* §5.8, caps POWER_LEVEL */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	remappr_cluster_side_tail(&payload[len]); /* §5.2, caps SIDE_STATUS */
	len += REMAPPR_NODE_HB_SIDE_LEN;
#endif

	nb_send_control(p, REMAPPR_PKT_HEARTBEAT, REMAPPR_CTRL_BROADCAST,
			payload, (uint16_t)len);
}

/* ---- time-sync exchange (§23) -------------------------------------------- *
 * Child-initiated, disambiguated by payload length: a 4-byte TIME_SYNC is a
 * SYNC_REQ, a 16-byte one is a SYNC_RESP. The child stamps t1 and sends a REQ;
 * the parent stamps t2 (rx) and t3 (tx) and answers with a RESP echoing t1 and
 * carrying its own offset-to-root; the child stamps t4 and folds the sample. */

void nb_send_sync_req(struct nb_port *p, uint32_t now)
{
	struct remappr_sync_req req = {.t1 = nb_ts_now()};
	uint8_t payload[REMAPPR_SYNC_REQ_WIRE];
	int n = remappr_sync_req_encode(&req, payload, sizeof(payload));

	if (n > 0) {
		/* A newer REQ supersedes an unanswered one: a late RESP to the old
		 * t1 no longer matches and is dropped. */
		p->sync_t1 = req.t1;
		p->sync_pending = true;
		p->last_sync_ms = now;
		nb_send_control(p, REMAPPR_PKT_TIME_SYNC, NB_MY_NODE_ID,
				payload, (uint16_t)n);
	}
}

void nb_send_sync_resp(struct nb_port *p, uint32_t t1, uint32_t t2)
{
	const uint32_t t3 = nb_ts_now();
	struct remappr_sync_resp resp = {
		.t1 = t1,
		.t2 = t2,
		.t3 = t3,
		/* Forward OUR offset to the clock root so the child chains to it
		 * (§23): a relay advertises its upstream offset carried forward to
		 * t3 by its tracked rate; the main's upstream is unsynced (0),
		 * making it the root. Not p->ts — that is the child-facing port and
		 * is never synced as a child. */
		.parent_root_offset = nb_upstream >= 0
			? (int32_t)(remappr_timesync_to_root(&nb_ports[nb_upstream].ts, t3) - t3)
			: 0,
	};
	uint8_t payload[REMAPPR_SYNC_RESP_WIRE];
	int n = remappr_sync_resp_encode(&resp, payload, sizeof(payload));

	if (n > 0) {
		nb_send_control(p, REMAPPR_PKT_TIME_SYNC, p->join.short_id,
				payload, (uint16_t)n);
	}
}

/* The §19 config-replication exchange (nb_cfg_send_req / nb_cfg_serve_req /
 * nb_cfg_on_parent_ident / nb_cfg_on_chunk) lives in node_bus_config_sync.c. */

/* The §6 election control-plane (nb_flood_control / nb_send_offer /
 * nb_send_beacon / nb_send_handover / nb_release_all_ports / nb_run_elect_actions
 * / nb_handle_election / nb_service_election) lives in node_bus_election.c. */

/* ---- join FSM action dispatch (main side) -------------------------------- */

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
	/* §5 roster: a direct child just got its id — add it to the cluster
	 * view and flood the new snapshot. */
	nb_roster_on_member(p->join.short_id);
}

void nb_run_actions(struct nb_port *p, uint32_t actions, uint32_t now)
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
		/* The parent does not wait out the child's §19 pull: the child pulls
		 * on its own (it watches our HEARTBEAT identity, see
		 * node_bus_config_sync.c), so the link goes READY now. */
		LOG_DBG("%s: config differs — child pulls (§19)", p->name);
		nb_run_actions(p, remappr_join_config_synced(&p->join, now), now);
	}
	if (actions & REMAPPR_JOIN_ACT_MARK_READY) {
		p->ready = true;
		p->last_rx_ms = now;
		LOG_INF("%s: READY (short-id %u, ver %u)", p->name,
			p->join.short_id, p->join.negotiated_ver);
	}
	if (actions & REMAPPR_JOIN_ACT_SYNTHESIZE_RELEASES) {
		nb_port_release_held(p);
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
/* The ingress packet pipeline (nb_handle_input, the §12 short-id routing
 * nb_send_route / nb_route_request_id / nb_handle_route, nb_handle_control,
 * nb_process_frame and nb_drain_rx) lives in node_bus_rx.c. */

/* ---- presence + liveness ------------------------------------------------- */

bool nb_detect_level(struct nb_port *p)
{
	if (p->link->present != NULL) {
		return p->link->present(p);
	}
	if (p->detect.port != NULL) {
		int v = gpio_pin_get_dt(&p->detect);

		return v > 0;
	}
	return p->detect_virt;
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
/* §N5a: this node's own known stall (a config COMMIT flash erase) starves the
 * node_bus thread, so on resume every READY port looks silent. Refresh the rx
 * stamps to now so the stall is not mistaken for a peer departure. */
void nb_refresh_rx_all(void)
{
	uint32_t now = nb_now();

	for (int i = 0; i < NB_PORT_COUNT; i++) {
		nb_ports[i].last_rx_ms = now;
	}
}

/* §N5a: promote to standalone-main after losing the coordinator. Force the role
 * (nb_degraded), then run the roster/role-transition path so the §N4b-3 event
 * reaches a subscribed host and downstream children learn the new main. The
 * configured role (nb_role_ovr) is left intact for restoration on rejoin. */
static void nb_degrade_to_standalone(void)
{
	if (nb_degraded) {
		return;
	}
	nb_degraded = true;
	nb_rejoin_since = 0;
	LOG_WRN("coordinator lost — degrading to standalone-main");
	nb_roster_on_become_main();
}

/* §N5a: once degraded, demote back to follower after the upstream has been
 * continuously READY for the rejoin-hysteresis window (a completed join implies a
 * stable link; the dwell guards against a flapping parent). Node-level state, so
 * this runs once per tick rather than per port. */
static void nb_service_degrade(uint32_t now)
{
	if (!nb_degraded) {
		return;
	}

	struct nb_port *up = (nb_upstream >= 0) ? &nb_ports[nb_upstream] : NULL;
	bool rejoined = up != NULL && up->ready && up->child >= NB_CHILD_READY;

	if (!rejoined) {
		nb_rejoin_since = 0;
		return;
	}
	if (nb_rejoin_since == 0) {
		nb_rejoin_since = now;
		return;
	}
	if ((now - nb_rejoin_since) >=
	    CONFIG_REMAPPR_NODE_BUS_REJOIN_HYSTERESIS_MS) {
		nb_degraded = false;
		nb_rejoin_since = 0;
		LOG_INF("coordinator restored — rejoining as follower");
		nb_roster_on_become_follower();
	}
}
#endif /* CONFIG_REMAPPR_NODE_BUS_FAILOVER */

/* A peer is (being) joined on this port: either side of the handshake has moved
 * past HELLO. An INCOMPATIBLE port (§36) is idle, not engaged. */
static bool nb_link_engaged(const struct nb_port *p)
{
	return p->ready || p->child >= NB_CHILD_HELLO_SENT ||
	       (p->join.state >= REMAPPR_JOIN_TIME_SYNC &&
		p->join.state <= REMAPPR_JOIN_READY);
}

/* One teardown for a port whose peer is gone — its DETECT line dropped or its
 * heartbeats stopped. Chosen by the port's DIRECTION, not by this node's role: a
 * relay is the parent on its downstream ports and a child on its upstream one. */
static void nb_port_departed(struct nb_port *p, uint32_t now)
{
	bool was_ready = p->ready;
	/* Captured before the join FSM resets: the short-id this port's child was
	 * granted, if its join got that far. */
	bool had_id = p->join.state >= REMAPPR_JOIN_TIME_SYNC &&
		      p->join.state <= REMAPPR_JOIN_READY;
	uint16_t sid = p->join.short_id;

	p->ready = false;
	p->sync_pending = false; /* resync on rejoin (§23) */
	p->awaiting_id = false;  /* re-request a short-id on rejoin (§12) */
	p->peer_caps = 0U;       /* re-learned from the next HELLO */
	p->peer_flags = 0U;      /* a BUSY grace belonged to the departed peer */
	p->peer_status_seen = false; /* its role too: re-learned from its heartbeat */
	nb_power_departed(p);    /* §5.8: its hold and its level go with it */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	nb_fnr_departed(p);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	remappr_cluster_on_peer_side((uint8_t)(p - nb_ports), NULL, false); /* §5.2 */
#endif

	/* Release held keys (rule 21) before the ids go: a mode-A coordinator
	 * resolves each release through the src -> UID map the release forgets. */
	nb_run_actions(p, remappr_join_detect(&p->join, false, now), now);

	if (p->dir == NB_DOWNSTREAM) {
		/* The subtree's ids, roster, identity. Also on a main that just lost
		 * the role (its port turns): what it granted ends with it. A relay
		 * granted none, so this is a no-op there. */
		nb_release_port_ids(p);
		if (!nb_role_is_main() && had_id && sid != 0U) {
			nb_route_release((uint8_t)(p - nb_ports), sid); /* tell the main */
		}
		return;
	}

	/* Child side: we lost our parent. */
	p->child = NB_CHILD_IDLE;
	p->my_short_id = 0U;           /* forward nothing until re-assigned */
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	remappr_app_loop_wake(); /* the uplink re-reads the link now */
#endif
	remappr_timesync_init(&p->ts); /* the parent's clock may have restarted */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	nb_pulling = false;            /* re-pull on rejoin (§19) */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	/* §N5a: losing a live PARENT means we have no coordinator — promote to
	 * standalone-main so the local keymap keeps typing on our own host link. */
	if (was_ready) {
		nb_degrade_to_standalone();
	}
#else
	ARG_UNUSED(was_ready);
#endif
}

static void nb_service_detect(struct nb_port *p, uint32_t now)
{
	bool level = nb_detect_level(p);

	if (level == p->detect_last) {
		return;
	}
	p->detect_last = level;
	if (level) {
		nb_run_actions(p, remappr_join_detect(&p->join, true, now), now);
	} else {
		nb_port_departed(p, now);
	}
}

/* A downstream join whose HELLO went unanswered twice is abandoned to IDLE until
 * DETECT rises again. Without a DETECT line that edge never comes, nor does it
 * when a child power-cycles while plugged in, and a child only ever answers a
 * parent HELLO — so neither side would probe again and the link stayed down
 * until the parent rebooted. Re-probe on a slow cadence while DETECT is
 * asserted; an empty port costs one HELLO per period. */
static void nb_service_reprobe(struct nb_port *p, uint32_t now)
{
	if (CONFIG_REMAPPR_NODE_BUS_REPROBE_MS == 0 || p->dir != NB_DOWNSTREAM ||
	    p->join.state != REMAPPR_JOIN_IDLE || !nb_detect_level(p)) {
		return;
	}
	if ((now - p->last_probe_ms) < (uint32_t)CONFIG_REMAPPR_NODE_BUS_REPROBE_MS) {
		return;
	}
	p->last_probe_ms = now;
	nb_run_actions(p, remappr_join_detect(&p->join, true, now), now);
}

/* §8.2 direction: auto — face children while this node leads the cluster and
 * the parent otherwise. The configured role decides, not a §N5a degrade: a
 * follower whose coordinator went silent keeps facing it, so they rejoin when
 * it returns. With election the elected role decides. */
static enum nb_direction nb_auto_dir(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	bool lead = nb_role_is_main();
#else
	bool lead = (nb_role_ovr >= 0) ? (nb_role_ovr != 0) : NB_IS_MAIN;
#endif

	return lead ? NB_DOWNSTREAM : NB_UPSTREAM;
}

/* Turn an auto port when the role changed (a pushed config, an election): the
 * old link is torn down as a departure and the join starts afresh from the
 * other side. */
static void nb_service_direction(struct nb_port *p, int index, uint32_t now)
{
	if (!p->dir_auto) {
		return;
	}
	enum nb_direction want = nb_auto_dir();

	if (want == p->dir) {
		return;
	}
	LOG_INF("%s: role changed, port now faces the %s", p->name,
		(want == NB_DOWNSTREAM) ? "members" : "coordinator");
	nb_port_departed(p, now);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	if (want == NB_DOWNSTREAM) {
		nb_degraded = false; /* coordinator by config, not a lost parent */
	}
#endif
	p->dir = want;
	nb_upstream = (want == NB_UPSTREAM) ? index : -1;
	p->detect_last = false; /* facing members, probe afresh */
}

/* §23: a converged child keeps re-measuring its parent offset, so crystal drift
 * and a parent's own re-sync keep reaching its root-clock stamps. */
static void nb_service_resync(struct nb_port *p, uint32_t now)
{
	if (CONFIG_REMAPPR_NODE_BUS_RESYNC_MS == 0 || p->dir != NB_UPSTREAM ||
	    p->child != NB_CHILD_READY) {
		return;
	}
	if ((now - p->last_sync_ms) >= (uint32_t)CONFIG_REMAPPR_NODE_BUS_RESYNC_MS) {
		nb_send_sync_req(p, now);
	}
}

static void nb_service_liveness(struct nb_port *p, uint32_t now)
{
	/* Periodic heartbeat once the link is up. */
	if (nb_link_engaged(p) &&
	    (now - p->last_hb_ms) >= CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_MS) {
		p->last_hb_ms = now;
		nb_send_heartbeat(p);
	}

	/* A live child that missed our NODE_INFO (or whose SYNC_REQ was lost) keeps
	 * heartbeating, so silence never ends this join: start it over. */
	if (p->dir == NB_DOWNSTREAM && remappr_join_stalled(&p->join, now)) {
		LOG_WRN("%s: join stalled — starting over", p->name);
		nb_port_departed(p, now);
		p->detect_last = false;
	}

	/* Departure: an engaged port that has gone silent. Not only a READY one:
	 * a peer lost mid-join (a child reset or flashed after its HELLO, or a
	 * HELLO that was our own TX picked up on a floating RX line) leaves the
	 * join in TIME_SYNC/CONFIG_*. A live peer heartbeats from HELLO onward. */
	uint32_t departure_ms = CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS;

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	/* §N5a: a peer that flagged BUSY in its last heartbeat announced a planned
	 * stall — grant the longer grace so a known flash-erase/sleep does not trip
	 * a false departure (upstream, a false degrade). */
	if (p->peer_flags & REMAPPR_NODE_HB_FLAG_BUSY) {
		departure_ms = CONFIG_REMAPPR_NODE_BUS_BUSY_TIMEOUT_MS;
	}
#endif

	if (nb_link_engaged(p) && (now - p->last_rx_ms) >= departure_ms) {
		LOG_WRN("%s: heartbeat lost — departing", p->name);
		nb_port_departed(p, now);
		/* Re-arm: the DETECT line may still be asserted (silent link,
		 * not an unplug). Force a fresh rising edge so the join retries
		 * if the peer comes back without a physical re-plug. */
		p->detect_last = false;
	}
}

/* ---- async UART callback ------------------------------------------------- */

/* ---- thread -------------------------------------------------------------- */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
/* ---- §8 (N6) runtime node-bus baud switch -------------------------------- *
 * A node whose resolved link profile asks for a baud different from the
 * devicetree current-speed negotiates it with every peer that advertises
 * REMAPPR_NODE_CAP_BAUD_SWITCH: REQ(baud) -> ACK(baud), then both reconfigure
 * their USART. A switch that goes silent (the peer's silicon cannot sustain the
 * rate) reverts to the previous baud after NB_BAUD_CONFIRM_MS. The live
 * uart_configure() path is HW-validated; uart_emul ignores the rate, so the
 * native tests exercise the handshake, gating and revert bookkeeping only. */
#define NB_BAUD_CONFIRM_MS  300U
#define NB_BAUD_MAX_RETRIES 3U

enum nb_baud_phase {
	NB_BAUD_IDLE = 0,  /* converged: baud_cur == baud_target (or no target)  */
	NB_BAUD_WAIT_ACK,  /* initiator sent a REQ, awaiting the peer's ACK       */
	NB_BAUD_CONFIRM,   /* switched; awaiting an RX frame to confirm the link  */
};

static uint32_t nb_baud_rd(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void nb_baud_wr(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;         p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* Clamp a requested baud to the firmware-owned knob range (§8 constraint table). */
static uint32_t nb_baud_clamp(uint32_t baud)
{
	struct remappr_link_profile_limit lim;

	if (remappr_link_profile_limit(REMAPPR_LPK_USART_BAUD, &lim) !=
	    REMAPPR_LINK_PROFILE_OK) {
		return baud;
	}
	return baud < lim.min ? lim.min : (baud > lim.max ? lim.max : baud);
}

/* Reconfigure a port's UART to @p baud (quiesce RX, set the rate, re-arm). On
 * success updates p->baud_cur; the port is left armed either way. */
static int nb_port_apply_baud(struct nb_port *p, uint32_t baud)
{
	uint32_t cur;
	int rc = p->link->rate_get(p, &cur);

	if (rc != 0) {
		return rc; /* driver has no runtime config (e.g. uart_emul) */
	}
	if (cur == baud) {
		p->baud_cur = baud;
		return 0;
	}

	rc = p->link->reconfigure(p, baud);
	if (rc == 0) {
		p->baud_cur = baud;
		LOG_INF("%s: node-bus baud -> %u", p->name, baud);
	} else {
		LOG_ERR("%s: link rate %u failed (%d)", p->name, baud, rc);
	}
	return rc;
}

/* Enter CONFIRM after a switch: revert to @p prev if no valid RX frame arrives
 * before the deadline. */
static void nb_baud_enter_confirm(struct nb_port *p, uint32_t prev, uint32_t now)
{
	p->baud_prev = prev;
	p->baud_switch_rx = p->last_rx_ms;
	p->baud_deadline = now + NB_BAUD_CONFIRM_MS;
	p->baud_phase = NB_BAUD_CONFIRM;
}

/* Responder: the peer proposes a baud. Accept only if we both advertise the cap;
 * clamp it, ACK at the CURRENT baud (so the still-old-rate initiator hears it),
 * then switch under the flushed ACK. */
void nb_baud_on_req(struct nb_port *p, const uint8_t *payload, uint16_t len)
{
	if (len < 4U || !(p->peer_caps & REMAPPR_NODE_CAP_BAUD_SWITCH)) {
		return;
	}
	uint32_t baud = nb_baud_clamp(nb_baud_rd(payload));
	uint32_t prev = p->baud_cur;
	uint8_t  ack[4];

	nb_baud_wr(ack, baud);
	nb_send_control(p, REMAPPR_PKT_BAUD_SWITCH_ACK, REMAPPR_CTRL_BROADCAST, ack, 4U);
	nb_kick_tx(p); /* flush the ACK before the rate changes under it */

	if (baud != prev && nb_port_apply_baud(p, baud) == 0) {
		p->baud_target = baud; /* converged; do not counter-initiate */
		nb_baud_enter_confirm(p, prev, nb_now());
	} else {
		/* Already at @p baud, or the local switch could not apply — converge the
		 * target on the live rate so we neither counter-initiate nor loop. */
		p->baud_target = p->baud_cur;
		p->baud_phase = NB_BAUD_IDLE;
	}
}

/* Initiator: the peer ACKed our REQ. Switch to the agreed baud, then confirm. */
void nb_baud_on_ack(struct nb_port *p, const uint8_t *payload, uint16_t len)
{
	if (len < 4U || p->baud_phase != NB_BAUD_WAIT_ACK) {
		return; /* no REQ outstanding on this port */
	}
	uint32_t baud = nb_baud_clamp(nb_baud_rd(payload));
	uint32_t prev = p->baud_cur;

	if (baud != prev && nb_port_apply_baud(p, baud) == 0) {
		nb_baud_enter_confirm(p, prev, nb_now());
	} else {
		p->baud_target = p->baud_cur; /* nothing to do / failed — stop */
		p->baud_phase = NB_BAUD_IDLE;
		p->baud_deadline = 0U;
	}
}

/* Per-port service tick: initiate a REQ when the target differs from the live
 * rate and the peer supports the switch; time out a missing ACK (bounded
 * retries); and confirm or revert a completed switch. */
static void nb_service_baud(struct nb_port *p, uint32_t now)
{
	switch (p->baud_phase) {
	case NB_BAUD_IDLE:
		if (p->baud_target != 0U && p->baud_target != p->baud_cur &&
		    (p->peer_caps & REMAPPR_NODE_CAP_BAUD_SWITCH) &&
		    nb_link_engaged(p)) {
			uint8_t req[4];

			nb_baud_wr(req, p->baud_target);
			nb_send_control(p, REMAPPR_PKT_BAUD_SWITCH_REQ,
					REMAPPR_CTRL_BROADCAST, req, 4U);
			p->baud_phase = NB_BAUD_WAIT_ACK;
			p->baud_deadline = now + NB_BAUD_CONFIRM_MS;
		}
		break;
	case NB_BAUD_WAIT_ACK:
		if ((int32_t)(now - p->baud_deadline) >= 0) {
			if (++p->baud_retries >= NB_BAUD_MAX_RETRIES) {
				LOG_WRN("%s: BAUD_SWITCH got no ACK — giving up", p->name);
				p->baud_target = p->baud_cur; /* stop re-requesting */
				p->baud_retries = 0U;
			}
			p->baud_phase = NB_BAUD_IDLE; /* re-REQ next tick until capped */
			p->baud_deadline = 0U;
		}
		break;
	case NB_BAUD_CONFIRM:
		if (p->last_rx_ms != p->baud_switch_rx) {
			p->baud_phase = NB_BAUD_IDLE; /* a frame arrived at the new baud */
			p->baud_deadline = 0U;
			p->baud_retries = 0U;
		} else if ((int32_t)(now - p->baud_deadline) >= 0) {
			LOG_WRN("%s: new baud %u silent — reverting to %u", p->name,
				p->baud_cur, p->baud_prev);
			(void)nb_port_apply_baud(p, p->baud_prev);
			p->baud_target = p->baud_prev; /* do not immediately retry */
			p->baud_phase = NB_BAUD_IDLE;
			p->baud_deadline = 0U;
		}
		break;
	default:
		p->baud_phase = NB_BAUD_IDLE;
		break;
	}
}

/* §8 consumer: a resolved link profile's usart_baud, applied per port. Seeds the
 * target; nb_service_baud drives the negotiation once the peer is up. */
static void nb_baud_set_target(uint32_t baud)
{
	uint32_t clamped = nb_baud_clamp(baud);

	for (int i = 0; i < NB_PORT_COUNT; i++) {
		/* The same baud again (every COMMIT re-applies the profile) keeps
		 * the port's handshake: a switch awaiting its confirm frame keeps
		 * its revert. */
		if (nb_ports[i].baud_target == clamped) {
			continue;
		}
		nb_ports[i].baud_target = clamped;
		nb_ports[i].baud_phase = NB_BAUD_IDLE;
		nb_ports[i].baud_retries = 0U;
	}
}
#endif /* CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH) || IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
#define NB_LINK_PROFILE_CONSUMER 1
/* A link profile applied once the bus is up (a config COMMIT, on the main loop)
 * is staged here and applied by the node_bus thread, which owns the per-port
 * baud handshake and the election FSM. */
static struct k_spinlock            nb_lp_lock;
static struct remappr_link_profile nb_lp_req;
static bool                        nb_lp_req_pending;

/* Apply a profile on the thread that owns its consumers (or before init). */
static void nb_link_profile_apply_now(const struct remappr_link_profile *p)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
	nb_baud_set_target(p->usart_baud);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	nb_link_profile = *p;
	if (nb_inited) {
		nb_elect_apply_profile();
	} else {
		nb_link_profile_pending = true;
	}
#endif
}

/* node_bus thread: take a staged profile, if one is waiting. */
static void nb_service_link_profile(void)
{
	struct remappr_link_profile p;
	bool have = false;

	K_SPINLOCK(&nb_lp_lock) {
		if (nb_lp_req_pending) {
			p = nb_lp_req;
			nb_lp_req_pending = false;
			have = true;
		}
	}
	if (have) {
		nb_link_profile_apply_now(&p);
	}
}
#endif

/* Advance the port's join FSM — except while a relay holds its child's join in
 * HELLO_WAIT for the main's short-id grant (§12): the grant crosses every hop to
 * the main and back, which can outlast the HELLO timeout. Bounded, so a lost
 * grant still falls through to the normal retry/abandon. */
static void nb_service_join_tick(struct nb_port *p, uint32_t now)
{
	if (p->awaiting_id) {
		if ((now - p->awaiting_since) <
		    2U * (uint32_t)CONFIG_REMAPPR_NODE_BUS_HELLO_TIMEOUT_MS) {
			return;
		}
		LOG_WRN("%s: no short-id grant — retrying the join", p->name);
		p->awaiting_id = false;
	}
	nb_run_actions(p, remappr_join_tick(&p->join, now), now);
}

static void nb_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		uint32_t now = nb_now();

#if defined(NB_LINK_PROFILE_CONSUMER)
		nb_service_link_profile(); /* a COMMIT's profile, before the ports run */
#endif
		for (int i = 0; i < NB_PORT_COUNT; i++) {
			struct nb_port *p = &nb_ports[i];

			nb_service_direction(p, i, now);
			if (p->link->service != NULL) {
				p->link->service(p, now);
			}
			nb_service_detect(p, now);
			nb_drain_rx(p, now);
			nb_service_join_tick(p, now);
			nb_service_liveness(p, now);
			nb_service_reprobe(p, now);
			nb_service_resync(p, now);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
			nb_service_input_refresh(p, now);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
			nb_service_baud(p, now);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
			nb_fnr_service(p, now);
#endif
			nb_kick_tx(p);
		}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
		nb_service_degrade(now);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_POWER)
		nb_power_service(); /* §5.8: follow the parent, cap while parenting */
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
		nb_service_election(now);
		for (int i = 0; i < NB_PORT_COUNT; i++) {
			nb_kick_tx(&nb_ports[i]); /* drain election sends queued above */
		}
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
		/* A config COMMIT or a cluster verb asked for it
		 * (remappr_node_bus_request_rehello): sent from here, the only thread
		 * that writes the ports. A main also floods the roster, which carries
		 * its cluster id (§5.1). */
		if (atomic_cas(&nb_rehello_req, 1, 0)) {
			nb_rehello_all();
			nb_roster_publish();
		}
#endif
#if NB_FORGET
		nb_forget_service(now);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_XFER)
		nb_ckey_service_offer(); /* an app-made key from a config load */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)
		/* F7-Q7: a member was removed; the flood carries the new key's MAC,
		 * which a wired member that missed it answers by asking again. */
		if (atomic_cas(&nb_rekey_req, 1, 0) && nb_ckey_rekey()) {
			nb_roster_publish();
		}
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
		/* §5.5: the config source committed, or finished an adoption. */
		if (atomic_cas(&nb_cfg_changed_req, 1, 0)) {
			nb_cfg_set_ident((uint32_t)atomic_get(&nb_cfg_new_version),
					 (uint32_t)atomic_get(&nb_cfg_new_crc));
		}
		if (atomic_cas(&nb_cfg_adopted_req, 1, 0)) {
			nb_cfg_adopt_done((int)atomic_get(&nb_cfg_adopted_rc));
		}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
		k_sem_take(&nb_wake, nb_fnr_timeout(K_MSEC(NB_TICK_MS)));
#else
		k_sem_take(&nb_wake, K_MSEC(NB_TICK_MS));
#endif
	}
}

/* ---- public API ---------------------------------------------------------- */

void remappr_node_bus_set_input_sink(remappr_node_bus_input_cb cb, void *user)
{
	nb_sink_cb = cb;
	nb_sink_user = user;
}

bool remappr_node_bus_src_uid(uint8_t src, uint8_t *uid_out, uint8_t *uid_len_out)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	if (src == 0U) {
		return false; /* 0 is the empty-slot sentinel, never a real short-id */
	}
	for (int i = 0; i < NB_CLUSTER_SRC_MAX; i++) {
		const struct nb_cluster_src *s = &nb_cluster_srcs[i];

		if (s->src == src) {
			if (uid_out != NULL) {
				memcpy(uid_out, s->uid, s->uid_len);
			}
			if (uid_len_out != NULL) {
				*uid_len_out = s->uid_len;
			}
			return true;
		}
	}
	return false;
#else
	ARG_UNUSED(src);
	ARG_UNUSED(uid_out);
	ARG_UNUSED(uid_len_out);
	return false;
#endif
}

bool remappr_node_bus_src_geometry(uint8_t src, uint8_t *rows_out, uint8_t *cols_out,
				   uint16_t *encoder_out, uint16_t *pointer_out)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	if (src == 0U) {
		return false; /* 0 is the empty-slot sentinel, never a real short-id */
	}
	for (int i = 0; i < NB_CLUSTER_SRC_MAX; i++) {
		const struct nb_cluster_src *s = &nb_cluster_srcs[i];

		if (s->src != src) {
			continue;
		}
		if (!s->has_geom) {
			return false; /* joined without the tail — nothing declared */
		}
		if (rows_out != NULL) {
			*rows_out = s->rows;
		}
		if (cols_out != NULL) {
			*cols_out = s->cols;
		}
		if (encoder_out != NULL) {
			*encoder_out = s->encoder_count;
		}
		if (pointer_out != NULL) {
			*pointer_out = s->pointer_count;
		}
		return true;
	}
	return false;
#else
	ARG_UNUSED(src);
	ARG_UNUSED(rows_out);
	ARG_UNUSED(cols_out);
	ARG_UNUSED(encoder_out);
	ARG_UNUSED(pointer_out);
	return false;
#endif
}

int remappr_node_bus_src_sliders(uint8_t src, uint8_t *count_out)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	if (src == 0U || count_out == NULL) {
		return -EINVAL;
	}
	for (int i = 0; i < NB_CLUSTER_SRC_MAX; i++) {
		if (nb_cluster_srcs[i].src == src) {
			*count_out = nb_cluster_srcs[i].slider_count;
			return 0;
		}
	}
	return -ENOENT;
#else
	ARG_UNUSED(src);
	ARG_UNUSED(count_out);
	return -ENOTSUP;
#endif
}

int remappr_node_bus_set_sliders(uint8_t count)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	nb_own_geom.slider_count = count;
	return 0;
#else
	ARG_UNUSED(count);
	return -ENOTSUP;
#endif
}

void remappr_node_bus_set_departed_cb(remappr_node_bus_departed_cb cb, void *user)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	nb_departed_cb = cb;
	nb_departed_user = user;
#else
	ARG_UNUSED(cb);
	ARG_UNUSED(user);
#endif
}

int remappr_node_bus_set_geometry(uint8_t rows, uint8_t cols,
				  uint16_t encoder_count, uint16_t pointer_count)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	nb_own_geom.rows          = rows;
	nb_own_geom.cols          = cols;
	nb_own_geom.encoder_count = encoder_count;
	nb_own_geom.pointer_count = pointer_count;
	/* Declared only when there is a key space to place: a headless or
	 * buttons-only node advertises nothing and its HELLO is unchanged. */
	nb_own_geom.declared = ((uint32_t)rows * cols) > 0U;
	return 0;
#else
	ARG_UNUSED(rows);
	ARG_UNUSED(cols);
	ARG_UNUSED(encoder_count);
	ARG_UNUSED(pointer_count);
	return -ENOTSUP;
#endif
}

int remappr_node_bus_add_control_handler(uint8_t type,
					 remappr_node_bus_control_cb cb,
					 void *user)
{
	struct nb_ctrl_handler *free_slot = NULL;

	if (cb == NULL) {
		return -EINVAL;
	}
	for (size_t i = 0; i < ARRAY_SIZE(nb_ctrl_handlers); i++) {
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
		LOG_ERR("no CONTROL handler slot for verb 0x%02x "
			"(CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS)", type);
		return -ENOMEM;
	}
	free_slot->type = type;
	free_slot->user = user;
	/* Publish cb last: the node_bus thread may already be dispatching, and a
	 * slot goes live the moment its cb is non-NULL. */
	barrier_dmem_fence_full();
	free_slot->cb = cb;
	return 0;
}

int nb_originate_control(uint8_t type, uint16_t dst, const uint8_t *payload,
			 uint16_t len, bool all_ports)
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

	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (all_ports || nb_ports[i].dir == NB_DOWNSTREAM) {
			(void)nb_send_control(&nb_ports[i], type, dst, payload, len);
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

int remappr_node_bus_send_control(uint8_t type, uint16_t dst,
				  const uint8_t *payload, uint16_t len)
{
	/* Flood out every downstream port toward the leaves (§7). */
	return nb_originate_control(type, dst, payload, len, false);
}

int remappr_node_bus_broadcast_control(uint8_t type, const uint8_t *payload, uint16_t len)
{
	/* Every port: a follower's broadcast must reach its parent too. */
	return nb_originate_control(type, REMAPPR_CTRL_BROADCAST, payload, len, true);
}

bool remappr_node_bus_tx_room(void)
{
	/* No lock: the count is one 16-bit read, and only a hint to the caller. */
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (nb_ports[i].txq.count >= CONFIG_REMAPPR_NODE_BUS_TX_DEPTH) {
			return false;
		}
	}
	return true;
}

uint32_t remappr_node_bus_cluster_now_us(void)
{
	/* The cluster clock is the ROOT's 1 MHz counter (§9/§23): a synced child
	 * maps its own µs into the root's domain, the root (and any unsynced node)
	 * reads its own. It is the same u32 µs count INPUT_EVENT stamps come from,
	 * so a coordinator ageing a forwarded event compares like with like. Only
	 * the root's µs mod 2^32 is shared over the wire, so it wraps — every
	 * ~71.6 min, on every node at the same instant. */
	uint32_t us = nb_ts_now();

	if (nb_upstream >= 0 && nb_ports[nb_upstream].ts.synced) {
		us = remappr_timesync_to_root(&nb_ports[nb_upstream].ts, us);
	}
	return us;
}

uint32_t remappr_node_bus_cluster_now_ms(void)
{
	return remappr_node_bus_cluster_now_us() / 1000U;
}

int remappr_node_bus_submit_input(const struct remappr_input_event *ev)
{
	return remappr_node_bus_submit_input_aged(ev, 0U);
}

int remappr_node_bus_submit_input_aged(const struct remappr_input_event *ev, uint32_t age_us)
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
	/* Not joined (or rejoining): there is no short-id to stamp yet, and a frame
	 * with src 0 or a stale id would reach a coordinator that cannot place it. */
	if (nb_ports[nb_upstream].child != NB_CHILD_READY) {
		return -EAGAIN;
	}

	local = *ev;
	local.src = (uint8_t)nb_ports[nb_upstream].my_short_id;
	/* §N4c / §5.10: stamp the root-corrected capture time (16 µs ticks, §23) so
	 * the coordinator orders cross-node events on one clock (mode A) and counts
	 * each member's link latency (§11.1, both modes). Only once time-sync has
	 * converged; otherwise the field stays as the caller left it (0) and the
	 * coordinator uses arrival time. The local clock is a free-running u32 µs
	 * count, so the capture time is a plain modular difference. */
	if (nb_ports[nb_upstream].ts.synced) {
		uint32_t at = nb_ts_now();

		if (age_us < REMAPPR_INPUT_EVENT_AGE_MAX_US) {
			at -= age_us;
		}
		local.timestamp = (uint16_t)((remappr_timesync_to_root(
			&nb_ports[nb_upstream].ts, at) / 16U) & 0xFFFFU);
	}
	return nb_forward_upstream(&local);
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

uint32_t remappr_node_bus_upstream_caps(void)
{
	/* Racy read of an aligned scalar the node_bus thread writes, like
	 * remappr_node_bus_peer_status. */
	return (nb_upstream >= 0) ? nb_ports[nb_upstream].peer_caps : 0U;
}

bool remappr_node_bus_position_mode_active(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* This node forwards RAW physical positions (mode A) only as a FOLLOWER whose
	 * configured fwd_mode is PHYSICAL and whose upstream coordinator advertised
	 * REMAPPR_NODE_CAP_POSITION (per-link negotiation, §5.2). A coordinator, a
	 * degraded standalone-main (nb_role_is_main), or a link to a mode-B coordinator
	 * (no cap — e.g. it failed its cluster-map validate) all stay mode B, so a
	 * follower never emits a position the other end cannot resolve. */
	bool follower = !nb_role_is_main();
	bool phys = nb_fwd_mode == REMAPPR_FWD_MODE_PHYSICAL;
	bool up = nb_upstream >= 0;
	uint32_t caps = up ? nb_ports[nb_upstream].peer_caps : 0U;

	if (follower) {
		LOG_DBG("posmode: phys=%d up=%d peer_caps=0x%x", phys, up, caps);
	}
	return follower && phys && up &&
	       (caps & REMAPPR_NODE_CAP_POSITION) != 0U;
#else
	return false;
#endif
}

uint32_t remappr_node_bus_role(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	return remappr_election_role(&nb_elect);
#else
	return nb_role_is_main() ? REMAPPR_ROLE_CLUSTER_MAIN
				 : (REMAPPR_ROLE_FOLLOWER | REMAPPR_ROLE_ROUTER);
#endif
}

int remappr_node_bus_peer_status(uint8_t port_index,
				 struct remappr_node_bus_peer_status *out)
{
	if (out == NULL || port_index >= NB_PORT_COUNT) {
		return -EINVAL;
	}

	/* Lock-free snapshot: the node_bus thread is the sole writer of these
	 * fields (nb_rx_peer_status), a diagnostics reader tolerates a racy read
	 * of aligned scalars — same contract as remappr_node_bus_port_ready. */
	const struct nb_port *p = &nb_ports[port_index];

	out->caps  = p->peer_caps;
	out->role  = p->peer_role;
	out->term  = p->peer_term;
	out->flags = p->peer_flags;
	out->ready = p->ready;
	out->seen  = p->peer_status_seen;
	out->rx_drops = p->rx_drops;
	return 0;
}

int remappr_node_bus_set_main(bool coordinator)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	/* The §6 election owns the runtime role, but the config-blob role still
	 * seeds the starting score (N5b-5): a coordinator campaigns at the USB top
	 * rank (like a static NB_MAIN pin), a follower at NONE. Latch it —
	 * kb_apply_role runs before remappr_node_bus_init — and, if the FSM is
	 * already up, re-seed its live score too. */
	nb_elect_seed_role = coordinator ? 1 : 0;
	if (nb_inited) {
		nb_elect_cfg.self.transport_class = coordinator ?
			(uint8_t)REMAPPR_XPORT_USB : (uint8_t)REMAPPR_XPORT_NONE;
	}
	return 0;
#else
	nb_role_ovr = coordinator ? 1 : 0;
	return 0;
#endif
}

int remappr_node_bus_apply_link_profile(const struct remappr_link_profile *p)
{
	if (p == NULL) {
		return -EINVAL;
	}
#if defined(NB_LINK_PROFILE_CONSUMER)
	/* §8 (N6): the profile's node-bus baud (negotiated per peer by
	 * nb_service_baud) and §6 election cadence. Before init (the boot
	 * config-load path) nothing else runs: apply here. After it the
	 * node_bus thread owns both, so stage the profile for it. */
	if (!nb_inited) {
		nb_link_profile_apply_now(p);
		return 0;
	}
	K_SPINLOCK(&nb_lp_lock) {
		nb_lp_req = *p;
		nb_lp_req_pending = true;
	}
	k_sem_give(&nb_wake);
#else
	ARG_UNUSED(p); /* no profile consumer in this build */
#endif
	return 0;
}

int remappr_node_bus_set_busy(bool busy)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	/* Raise/clear the BUSY heartbeat flag (§N5a): a watcher then grants the
	 * extended departure grace so this node's planned stall (a config COMMIT
	 * flash erase, a sleep window) is not read as a departure. The flag is
	 * picked up by the next periodic heartbeat; bracket a known stall with
	 * set_busy(true)/set_busy(false). Single aligned-bool store, lock-free. */
	nb_busy = busy;
	return 0;
#else
	ARG_UNUSED(busy);
	return -ENOTSUP;
#endif
}

int remappr_node_bus_set_fwd_mode(uint8_t mode)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* Record the config-selected forwarding mode (§N4c); the next HELLO reads
	 * it to decide whether to advertise REMAPPR_NODE_CAP_POSITION. Single aligned
	 * store, lock-free — the node_bus thread only reads it. */
	nb_fwd_mode = mode;
	return 0;
#else
	ARG_UNUSED(mode);
	return -ENOTSUP;
#endif
}

int remappr_node_bus_set_cluster_resolvable(bool resolvable)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §6 N5b: gates whether a mode-A MAIN advertises CAP_POSITION (a promoted
	 * main with no map retracts it). Single aligned store, read by the HELLO
	 * builder via nb_fwd_mode_effective(). */
	nb_cluster_resolvable = resolvable;
	return 0;
#else
	ARG_UNUSED(resolvable);
	return -ENOTSUP;
#endif
}

/* pattern-check: skip idempotent runtime retract, mirrors set_cluster_resolvable */
int remappr_node_bus_retract_position(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	if (!nb_cluster_resolvable) {
		return 0; /* already mode B — nothing to retract */
	}
	/* An unplaceable follower means this node's cluster map is incomplete, so it
	 * can no longer be trusted to resolve raw positions: drop mode A cluster-wide
	 * (every follower falls back to self-resolved HID) and re-advertise. */
	nb_cluster_resolvable = false;
	nb_rehello_all();
	return 0;
#else
	return -ENOTSUP;
#endif
}

uint16_t remappr_node_bus_my_short_id(void)
{
	if (nb_role_is_main()) {
		return NB_MY_NODE_ID;
	}
	return (nb_upstream >= 0) ? nb_ports[nb_upstream].my_short_id : 0U;
}

void remappr_node_bus_config_changed(uint32_t version, uint32_t crc)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	atomic_set(&nb_cfg_new_version, (atomic_val_t)version);
	atomic_set(&nb_cfg_new_crc, (atomic_val_t)crc);
	atomic_set(&nb_cfg_changed_req, 1);
	k_sem_give(&nb_wake);
#else
	ARG_UNUSED(version);
	ARG_UNUSED(crc);
#endif
}

void remappr_node_bus_config_adopted(int rc)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
	atomic_set(&nb_cfg_adopted_rc, rc);
	atomic_set(&nb_cfg_adopted_req, 1);
	k_sem_give(&nb_wake);
#else
	ARG_UNUSED(rc);
#endif
}

int remappr_node_bus_request_rehello(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	atomic_set(&nb_rehello_req, 1);
	k_sem_give(&nb_wake);
	return 0;
#else
	return -ENOTSUP;
#endif
}

#if NB_FORGET
/* The direct child @p short_id on a sealed (peer) port, any joined peer child
 * for REMAPPR_NODE_BUS_FORGET_PEER, or NULL. */
static struct nb_port *nb_forget_port(uint16_t short_id)
{
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		struct nb_port *p = &nb_ports[i];

		if (p->dir == NB_DOWNSTREAM && p->link != NULL && p->link->sealed &&
		    p->join.state == REMAPPR_JOIN_READY &&
		    (short_id == REMAPPR_NODE_BUS_FORGET_PEER || p->join.short_id == short_id)) {
			return p;
		}
	}
	return NULL;
}

int remappr_node_bus_forget_member(uint16_t short_id)
{
	if (!nb_role_is_main()) {
		return -EPERM;
	}
	/* Read off this thread: a member joining or leaving meanwhile at worst
	 * turns the answer; the node_bus thread looks again before it acts. */
	if (short_id != REMAPPR_NODE_BUS_FORGET_PEER && nb_forget_port(short_id) == NULL) {
		const bool online = short_id != 0U && short_id <= NB_SID_MAX &&
				    nb_sid_in_use(short_id);

		/* Ruling F-a / F-i: a wired or deeper member would be handed the new
		 * key again; unplug it first. */
		return online ? -EBUSY : -EINVAL;
	}
	if (!atomic_cas(&nb_forget_req, 0, (atomic_val_t)(BIT(16) | short_id))) {
		return -EBUSY;
	}
	k_sem_give(&nb_wake);
	return 0;
}

/* The member hears CLUSTER_REMOVED before its bond goes: the frame waits in the
 * peer link's queue for the member's next poll. */
#define NB_FORGET_GRACE_MS 300U
BUILD_ASSERT(NB_REMOVED_DEAF_MS > NB_FORGET_GRACE_MS);

void nb_forget_service(uint32_t now)
{
	static uint32_t drop_at;
	static bool told;
	const atomic_val_t req = atomic_get(&nb_forget_req);

	if (req == 0) {
		return;
	}
	if (!told) {
		struct nb_port *p = nb_forget_port((uint16_t)(req & 0xFFFF));

		told = true;
		drop_at = now;
		if (p != NULL) {
			/* Ruling F-b: best effort, nothing waits for it. */
			(void)nb_send_control(p, REMAPPR_PKT_CLUSTER_REMOVED, p->join.short_id,
					      NULL, 0U);
			drop_at = now + NB_FORGET_GRACE_MS;
		}
		return;
	}
	if ((int32_t)(now - drop_at) < 0) {
		return;
	}
	const int err = remappr_peer_forget();

	if (err != 0) {
		LOG_WRN("forget: peer bond not dropped (%d)", err);
	}
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)
	/* Ruling F-d: a device-made key turns now; an app-made one is the app's. */
	if (nb_ckey_rekey()) {
		nb_roster_publish();
	}
#endif
	LOG_INF("member 0x%04x forgotten", (unsigned int)(req & 0xFFFF));
	told = false;
	atomic_set(&nb_forget_req, 0);
}

void nb_forget_on_removed(struct nb_port *p, uint16_t len)
{
	/* Only from our parent over a link that sealed the frame: a cleartext
	 * wire must not be a way to split a node off. */
	if (len != 0U || p->dir != NB_UPSTREAM || p->link == NULL || !p->link->sealed) {
		return;
	}
	LOG_INF("the coordinator removed this node");
	p->removed = true;
	p->removed_ms = nb_now();
	/* Ruling F-f: the cluster settings only (key, side, id). */
	nb_ckey_forget();
	(void)remappr_node_bus_set_cluster_psk(NULL, 0U);
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	remappr_cluster_on_removed();
#endif
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)
int remappr_node_bus_request_rekey(void)
{
	if (!nb_role_is_main()) {
		return -EPERM;
	}
	atomic_set(&nb_rekey_req, 1);
	k_sem_give(&nb_wake);
	return 0;
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
/* Re-send HELLO on every port so peers re-negotiate this node's caps after a
 * role/mode change — §6 N5b: a freshly-promoted main re-advertises here and, with
 * no cluster map, retracts CAP_POSITION so its followers fall back to mode B. */
void nb_rehello_all(void)
{
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		nb_send_hello(&nb_ports[i]);
	}
}
#endif

bool remappr_node_bus_cluster_psk_present(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	return nb_cluster_psk_present;
#else
	return false;
#endif
}

int remappr_node_bus_set_cluster_psk(const uint8_t *psk, size_t len)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	if (psk == NULL || len == 0U) {
		(void)memset(nb_cluster_psk, 0, sizeof(nb_cluster_psk));
		nb_cluster_psk_present = false;
		return 0;
	}
	if (len != REMAPPR_CLUSTER_PSK_LEN) {
		return -EINVAL;
	}
	(void)memcpy(nb_cluster_psk, psk, REMAPPR_CLUSTER_PSK_LEN);
	nb_cluster_psk_present = true;
	return 0;
#else
	ARG_UNUSED(psk);
	ARG_UNUSED(len);
	return -ENOTSUP;
#endif
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECT_MAC)
/* Expose the provisioned cluster PSK to the election-MAC glue TU
 * (node_bus_elect_mac.c). @return the present flag; *psk_out points at the
 * REMAPPR_CLUSTER_PSK_LEN-byte key when present. */
bool nb_cluster_psk_get(const uint8_t **psk_out)
{
	if (psk_out != NULL) {
		*psk_out = nb_cluster_psk;
	}
	return nb_cluster_psk_present;
}
#endif

int remappr_node_bus_load_config(const uint8_t *blob, size_t len)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE)
	if (!nb_inited || blob == NULL || len == 0) {
		return -EINVAL;
	}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	nb_busy = true; /* §N5a: announce the flash-erase stall to our watchers */
#endif
	int rc = nb_ram_adopt(blob, len);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	nb_busy = false;
	nb_refresh_rx_all(); /* our own stall must not read as a parent departure */
#endif
	return rc == 0 ? 0 : -EINVAL;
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
	if (p->bus != NULL && !device_is_ready(p->bus)) {
		LOG_ERR("%s: link device not ready", p->name);
		return -ENODEV;
	}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
	/* §8 (N6): seed the live baud from the devicetree current-speed so a revert
	 * restores exactly the boot rate. A driver without runtime config leaves
	 * baud_cur 0 — a switch's target-differs guard then never latches a wrong
	 * "current" rate. */
	{
		uint32_t rate;

		if (p->link->rate_get(p, &rate) == 0) {
			p->baud_cur = rate;
		}
	}
#endif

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

	p->rx_stop = false;
	return p->link->rx_start(p);
}

/* Undo nb_port_setup() on the ports a failed init already armed, so their UARTs
 * stop filling rings no thread drains and a retried init can arm them again. */
static void nb_ports_disarm(int count)
{
	for (int i = 0; i < count; i++) {
		nb_ports[i].rx_stop = true;
		nb_ports[i].link->rx_stop(&nb_ports[i]);
	}
	nb_upstream = -1;
}

int remappr_node_bus_init(void)
{
	if (nb_inited) {
		return 0;
	}
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	(void)remappr_cluster_init(); /* before the first HELLO carries it */
#endif

	for (int i = 0; i < NB_PORT_COUNT; i++) {
		struct nb_port *p = &nb_ports[i];

		p->link = nb_port_dt[i].link;
		p->bus = nb_port_dt[i].bus;
		p->detect = nb_port_dt[i].detect;
		p->dir_auto = (nb_port_dt[i].dir == NB_AUTO);
		p->dir = p->dir_auto ? nb_auto_dir() : nb_port_dt[i].dir;
		p->name = nb_port_dt[i].name;
		p->assign_short_id = (uint16_t)(i + 1);

		p->join_cfg.debounce_ms = CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS;
		p->join_cfg.hello_timeout_ms =
			CONFIG_REMAPPR_NODE_BUS_HELLO_TIMEOUT_MS;
		p->join_cfg.local_proto_min = REMAPPR_NODE_PROTO_VERSION;
		p->join_cfg.local_proto_max = REMAPPR_NODE_PROTO_VERSION;
		p->join_cfg.assign_short_id = p->assign_short_id;
		p->join_cfg.local_config_hash = 0; /* §19: seeded by nb_cfg_refresh_ident */

		int rc = nb_port_setup(p, i);

		if (rc != 0) {
			nb_ports_disarm(i);
			return rc;
		}
	}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	/* Seed the election score from Kconfig (§6). The UID mirrors the HELLO
	 * UID, so the inverted-UID tiebreak orders nodes by it. */
	nb_elect_cfg.self.transport_class =
		(uint8_t)CONFIG_REMAPPR_NODE_BUS_TRANSPORT_CLASS;
	nb_elect_cfg.self.config_priority =
		(uint8_t)CONFIG_REMAPPR_NODE_BUS_MAIN_PRIORITY;
	/* A config-blob role designation (N5b-5), latched by set_main before this
	 * runs (kb_apply_role at config-load), overrides the Kconfig transport-class
	 * seed: coordinator -> USB top rank, follower -> NONE. */
	if (nb_elect_seed_role == 1) {
		nb_elect_cfg.self.transport_class = (uint8_t)REMAPPR_XPORT_USB;
	} else if (nb_elect_seed_role == 0) {
		nb_elect_cfg.self.transport_class = (uint8_t)REMAPPR_XPORT_NONE;
	}
	/* §19: nb_cfg_refresh_ident() raises it while a replicated config is held. */
	nb_elect_cfg.self.config_crc_valid = false;
	nb_elect_cfg.my_node_id = NB_MY_NODE_ID;
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	/* The chip-derived UID the HELLO carries (§9.4): two halves flashed with
	 * one image share a node-id, so that would leave their tie unbroken. */
	nb_elect_cfg.self.uid_len = REMAPPR_NODE_UID_LEN;
	(void)remappr_node_uid(nb_elect_cfg.self.uid);
	/* Our BEACON root too: a follower drops a beacon rooted at its own id as
	 * its own echo, so a shared node-id re-ran the election every few beats.
	 * shortcut: a 16-bit fold of the UID, a pair collides 1 in 65536; widen
	 * the beacon root if that ever bites. No chip id keeps the node-id. */
	const uint16_t uid16 = (uint16_t)(nb_elect_cfg.self.uid[0] |
					  ((uint16_t)nb_elect_cfg.self.uid[1] << 8));

	if (uid16 != 0U) {
		nb_elect_cfg.my_node_id = uid16;
	}
#else
	nb_elect_cfg.self.uid_len = 4;
	nb_elect_cfg.self.uid[0] = (uint8_t)(NB_MY_NODE_ID & 0xFF);
	nb_elect_cfg.self.uid[1] = (uint8_t)(NB_MY_NODE_ID >> 8);
	nb_elect_cfg.self.uid[2] = 0xAA;
	nb_elect_cfg.self.uid[3] = 0x55;
#endif
	nb_elect_cfg.t_elect_ms = CONFIG_REMAPPR_NODE_BUS_T_ELECT_MS;
	nb_elect_cfg.heartbeat_ms = CONFIG_REMAPPR_NODE_BUS_ELECT_HEARTBEAT_MS;
	nb_elect_cfg.heartbeat_miss_limit =
		(uint8_t)CONFIG_REMAPPR_NODE_BUS_ELECT_MISS_LIMIT;
	nb_elect_cfg.candidacy_stable_ms =
		CONFIG_REMAPPR_NODE_BUS_CANDIDACY_STABLE_MS;
	nb_elect_cfg.demotion_delay_ms = CONFIG_REMAPPR_NODE_BUS_DEMOTION_DELAY_MS;
	nb_elect_cfg.handover_min_interval_ms =
		CONFIG_REMAPPR_NODE_BUS_HANDOVER_MIN_INTERVAL_MS;
	nb_elect_cfg.challenge_ms = CONFIG_REMAPPR_NODE_BUS_CHALLENGE_MS;
	/* N6: overlay the config-blob link profile's cadence over the Kconfig
	 * defaults above. The FSM keeps a pointer to nb_elect_cfg, so a later
	 * set_main / link-profile edit applies to the live election directly. */
	if (nb_link_profile_pending) {
		nb_elect_apply_profile();
	}
	remappr_election_init(&nb_elect, &nb_elect_cfg);
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE)
	/* Dual-slot config store over the RAM backend; empty until a blob is
	 * loaded (remappr_node_bus_load_config) or pulled from the parent (§19). */
	(void)remappr_config_store_init(&nb_store, &nb_cfg_be, nb_cfg_scratch,
					NB_CFG_MAX);
	if (nb_cfg_src == NULL) {
		nb_cfg_src = &nb_ram_src;
	}
#endif
	nb_pulling = false;
	nb_cfg_refresh_ident();
#endif

	nb_ckey_init(); /* F7: the stored device-made key, before any roster */

	k_thread_create(&nb_thread, nb_stack,
			K_THREAD_STACK_SIZEOF(nb_stack), nb_thread_fn,
			NULL, NULL, NULL,
			CONFIG_REMAPPR_NODE_BUS_THREAD_PRIO, 0, K_NO_WAIT);
	k_thread_name_set(&nb_thread, "node_bus");

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	nb_cluster_src_reset(); /* §N4c mode-A: empty the short-id -> UID dispatch */
#endif

	nb_inited = true;
	(void)nb_roster_init(); /* after nb_inited — it registers a handler */
	/* Print the RESOLVED runtime role (nb_role_is_main consults the config-blob
	 * role_flags override applied by kb_apply_role at config-load, which runs
	 * before this), not the compile-time NB_IS_MAIN default — otherwise a node
	 * flipped to follower by its stored blob still logs "main" here. Falls back
	 * to NB_IS_MAIN when no override is set (e.g. a standalone build). */
	LOG_INF("node_bus up: %d port(s), role=%s, node-id=%u", NB_PORT_COUNT,
		nb_role_is_main() ? "main" : "node", NB_MY_NODE_ID);
	return 0;
}

#if !IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ROSTER)
/* Roster plane compiled out: the public API keeps its contract — an empty
 * roster (and no role observer is kept, see remappr/node_bus.h). */
int remappr_node_bus_roster_get(struct remappr_roster *out)
{
	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	return 0;
}
#endif /* !CONFIG_REMAPPR_NODE_BUS_ROSTER */
