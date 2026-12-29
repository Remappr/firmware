/*
 * Remappr node-bus subsystem — Zephyr glue that drives the pure node_proto
 * wire codec (lib/node_proto/include/remappr/node_proto.h) over real UART/USART ports
 * (architecture plan §11/§12).
 *
 * Responsibilities:
 *   - enumerate every devicetree remappr,node-bus-port and bring up its UART
 *     (async RX/TX) plus optional presence-detect GPIO;
 *   - run the per-port join pipeline (HELLO negotiation, short-ID assignment,
 *     time-sync + config-check) to READY, and tear it down on departure with
 *     synthesized key releases (rule 21);
 *   - deframe received packets, apply the forwarding decision, and either
 *     deliver INPUT_EVENTs locally (on the main) or queue them onward;
 *   - accept locally-generated input from this node's own scanner and route it
 *     upstream toward the main.
 *
 * The join TIME_SYNC step is a real §23 two-way exchange (re-run periodically
 * on a converged link, CONFIG_REMAPPR_NODE_BUS_RESYNC_MS). Config replication
 * (§19) is opt-in (CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC): a child pulls a newer
 * parent blob itself; without it CONFIG_CHECK compares a heartbeat hash. All of
 * it is exercised on uart_emul in CI and on the cluster simulator over
 * native-pty-uart.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_BUS_H_
#define REMAPPR_NODE_BUS_H_

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/iterable_sections.h>
#include <zephyr/toolchain.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/node_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Sink for INPUT_EVENTs that terminate at this node (i.e. this node is the
 * main and consumes them, or a port departed and its subtree's stuck keys must
 * be released). Invoked from the node_bus thread context.
 *
 * @param ev   the decoded input event (releases synthesized on departure have
 *             @p ev->pressed == false).
 * @param user the pointer passed to remappr_node_bus_set_input_sink().
 */
typedef void (*remappr_node_bus_input_cb)(const struct remappr_input_event *ev,
					  void *user);

/**
 * Register the local input sink (see remappr_node_bus_input_cb). Replaces any
 * previous registration. Pass NULL to detach.
 */
void remappr_node_bus_set_input_sink(remappr_node_bus_input_cb cb, void *user);

/* ==========================================================================
 * Downstream CONTROL plane (§7/§11) — flooded control verbs
 * ========================================================================== *
 * The reusable path for verbs that travel main -> leaves on the spanning tree
 * (RGB_SYNC, HID_LED_STATE, LAYER_STATE, HAPTIC_TRIGGER, DISPLAY_DATA, ...): the
 * main floods one CONTROL frame, every node applies the ones addressed to it (or
 * broadcast) via the control sink and forwards the rest onward. INPUT_EVENTs use
 * the separate upstream input sink above; this carries everything else.
 */

/**
 * Sink for CONTROL verbs delivered to THIS node — a frame unicast to our node id
 * (forwarding verdict CONSUME) or broadcast to the cluster (FLOOD). Join, route,
 * time-sync, config-sync and election frames are consumed internally and are NOT
 * delivered here; this sees the application/downstream verbs. Invoked from the
 * node_bus thread; @p payload (@p h->len bytes, NULL when len is 0) is valid only
 * for the duration of the call.
 */
typedef void (*remappr_node_bus_control_cb)(const struct remappr_ctrl_header *h,
					    const uint8_t *payload, void *user);

/**
 * Register a handler for one downstream CONTROL verb (see
 * remappr_node_bus_control_cb). @p type is the verb to receive (enum
 * remappr_pkt_type), or REMAPPR_PKT_NONE for a wildcard that sees every
 * delivered verb. Several subsystems can register side by side — one per verb
 * (RGB_SYNC, DISPLAY_DATA, HAPTIC_TRIGGER, ...). Registering the same (type, cb)
 * twice just updates @p user. @return 0, -ENOMEM (no free handler slot, see
 * CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS) or -EINVAL (NULL cb).
 */
int remappr_node_bus_add_control_handler(uint8_t type,
					 remappr_node_bus_control_cb cb,
					 void *user);

/**
 * Originate a downstream CONTROL verb and flood it out every downstream port
 * toward the leaves (§7). @p dst == REMAPPR_CTRL_BROADCAST reaches the whole
 * subtree; a node short-id targets one node. The frame is also delivered to this
 * node's own control sink, so the originator applies it too. Intended for the
 * main; a node with no downstream ports simply applies it locally.
 * @return 0, -ENODEV (not initialized) or a negative node_proto error.
 */
int remappr_node_bus_send_control(uint8_t type, uint16_t dst,
				  const uint8_t *payload, uint16_t len);

/**
 * Broadcast a CONTROL frame to the whole cluster: out of every port, upstream
 * too, and to this node's own control sink. Each node floods it on. For a
 * payload that names its own recipient (REMAPPR_PKT_RUCP_RELAY).
 * @return 0, -ENODEV (not initialized) or a negative node_proto error.
 */
int remappr_node_bus_broadcast_control(uint8_t type, const uint8_t *payload, uint16_t len);

/** Whether every port's TX queue can take one more frame. A CONTROL frame sent
 *  to a full queue is dropped, so a sender of a burst waits for this. */
bool remappr_node_bus_tx_room(void);

/**
 * Cluster-synced wall clock in milliseconds (§9 root domain) — a phase reference
 * every node shares, so time-driven downstream effects (RGB render) stay in
 * lockstep. It is the root's free-running 1 MHz counter (the clock mode-A
 * INPUT_EVENT stamps are taken in) divided to ms: a synced child maps its own
 * counter into the root's domain; the root, and any node not yet synced, reads
 * its own. Only the root's µs mod 2^32 crosses the wire, so the value wraps with
 * it — every ~71.6 min, on every node at the same instant.
 */
uint32_t remappr_node_bus_cluster_now_ms(void);

/** The same cluster clock in µs (the root's u32 counter): what an INPUT_EVENT
 * stamp is aged against (remappr_input_event_age_us). */
uint32_t remappr_node_bus_cluster_now_us(void);

/**
 * This node's own free-running 1 MHz clock, the one the time-sync exchange
 * stamps (§23; the sync clock is the HF cycle counter, never the millisecond
 * uptime). A true µs count truncated to u32, so it wraps every 2^32 µs
 * (~71.6 min) and the u32 differences the sync math takes stay valid across the
 * wrap. It must NOT come from k_cycle_get_32(): that wraps every 2^32 CYCLES
 * (26.8 s at 160 MHz), where the µs value would saw-tooth back to 0 instead of
 * wrapping at 2^32. An ESB peer's mini-hub beacons it (§8.4).
 */
static inline uint32_t remappr_node_bus_ts_now(void)
{
#if IS_ENABLED(CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER)
	return (uint32_t)k_cyc_to_us_floor64(k_cycle_get_64());
#else
	return (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks());
#endif
}

// pattern-check: skip — Observer extended: same callback-observer idiom as
// remappr_node_bus_control_cb above; plain typedef + getter, no new class.
/**
 * Copy the current §5 cluster roster (see <remappr/node_roster.h>) into @p out.
 * On the elected main this is the authoritative member table; on a follower it
 * is the latest ROSTER_SYNC snapshot (empty until one lands). Thread-safe.
 * @return 0 or -EINVAL. Compiled to an empty roster when
 * CONFIG_REMAPPR_NODE_BUS_ROSTER is off.
 */
struct remappr_roster;
int remappr_node_bus_roster_get(struct remappr_roster *out);

/**
 * An observer of THIS node's §5 election-role transitions. Every observer is
 * called from the node_bus thread with the new election-position bit
 * (REMAPPR_ROLE_CLUSTER_MAIN or REMAPPR_ROLE_FOLLOWER) whenever the election
 * promotes or demotes this node; the role the node boots with fires none.
 * Observers are a link-time list, so each service that follows the role
 * registers itself and none names the others: the radio link reports the role
 * to the dongle, the keyboard resets its forwarding caches and tells its host.
 * Called in no promised order; keep it short.
 *
 *     static void my_role_changed(uint8_t role) { ... }
 *     REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(my_service, my_role_changed);
 */
struct remappr_node_bus_role_observer {
	void (*changed)(uint8_t role);
};

#if defined(CONFIG_REMAPPR_NODE_BUS_ROSTER)
#define REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(_name, _changed)                                     \
	static const STRUCT_SECTION_ITERABLE(remappr_node_bus_role_observer, _name) = {            \
		.changed = (_changed),                                                             \
	}
#else
/* No roster plane, no role transitions: the observer is not kept. */
#define REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(_name, _changed)                                     \
	static const struct remappr_node_bus_role_observer _name __unused = {                      \
		.changed = (_changed),                                                             \
	}
#endif

/**
 * Observer for a mode-A CHILD's departure (§N4c): invoked from the node_bus
 * thread with the departed node's hardware UID when a coordinator's downstream
 * port loses a follower it had learned (heartbeat timeout — an unplug, not a
 * flap it recovers from within the grace). A coordinator that placed that
 * follower from its own declaration uses this to release its cluster address
 * range, so swapping modules does not slowly exhaust the address space.
 *
 * Fires only for a node whose identity the coordinator learned, i.e. a mode-A
 * child (@ref remappr_node_bus_src_uid). @p uid points at node_bus-owned storage
 * valid for the duration of the call.
 */
typedef void (*remappr_node_bus_departed_cb)(const uint8_t *uid, uint8_t uid_len,
					     void *user);

/** Register (or replace) the departure observer. Pass NULL to clear. */
void remappr_node_bus_set_departed_cb(remappr_node_bus_departed_cb cb, void *user);

/* pattern-check: skip slider count setter/getter beside the geometry pair */
/**
 * Declare how many sliders this node reports (slider cluster proposal A2). Non
 * zero advertises REMAPPR_NODE_CAP_SLIDERS and the HELLO slider tail, so a
 * coordinator places them and takes this node's REMAPPR_INPUT_SLIDER events.
 * @return 0, or -ENOTSUP without CONFIG_REMAPPR_NODE_BUS_POSITION_FWD.
 */
int remappr_node_bus_set_sliders(uint8_t count);

/**
 * The slider count mode-A source @p src declared in its HELLO (0 when it sent
 * no slider tail). @return 0, -ENOENT for an unknown source, -EINVAL, or
 * -ENOTSUP without CONFIG_REMAPPR_NODE_BUS_POSITION_FWD.
 */
int remappr_node_bus_src_sliders(uint8_t src, uint8_t *count_out);

/**
 * Bring up every devicetree node-bus port and start the node_bus thread.
 * Idempotent: a second call is a no-op. @return 0 or a negative errno.
 */
int remappr_node_bus_init(void);

/**
 * Submit an input event generated by THIS node's own scanner. On the main it is
 * delivered straight to the input sink; on a child it is framed and queued out
 * the upstream port toward the main. Thread-safe. @return 0, -ENODEV (no upstream
 * / not initialized), -EAGAIN (the upstream link has not finished joining, so
 * there is no short-id to stamp yet) or a negative node_proto error.
 */
int remappr_node_bus_submit_input(const struct remappr_input_event *ev);

/**
 * remappr_node_bus_submit_input() for an edge captured @p age_us before this
 * call. A follower stamps its edges (both modes, §5.10) with the root-clock time
 * of the capture rather than of the submit, so an edge that waited in the run loop
 * is still timed from when it happened on the coordinator. An age at or past
 * REMAPPR_INPUT_EVENT_AGE_MAX_US cannot be expressed and stamps the submit time.
 * Same return values.
 */
int remappr_node_bus_submit_input_aged(const struct remappr_input_event *ev, uint32_t age_us);

#if defined(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
/**
 * Hand over the whole state of this node's gamepad (@p fn
 * REMAPPR_FN_REPORT_GAMEPAD, its @p len byte report) for its coordinator
 * (docs/plans/universal-device-model.md §9.2). The newest state wins: one that has
 * not left yet is replaced. It leaves behind every queued frame, a change of axes
 * alone no sooner than 2 ms after the last report, and is repeated every 250 ms
 * while anything is held. Forgotten when the parent goes or stops taking reports:
 * submit again after that; the same state again costs nothing. Whether the
 * coordinator has a gamepad interface is for the caller to check
 * (remappr_node_bus_fn_report_taken()). Thread-safe.
 * @return 0, -EINVAL, -ENODEV (this node is the coordinator, or has no upstream
 * port), -EAGAIN (not joined) or -ENOTSUP (the parent does not take reports).
 */
int remappr_node_bus_fn_report(uint8_t fn, const uint8_t *data, uint8_t len);

/** Whether this node's parent says that function reports reach a coordinator that
 *  takes them and has function @p fn itself (cap 21 and its HELLO function bit; a
 *  relay repeats its own parent's answer). False without a parent. The run loop is
 *  woken when the parent greets again, for its answer may be another one. */
bool remappr_node_bus_fn_report_taken(uint8_t fn);

/** A member's function report, on the coordinator. @p src is a short-id granted
 *  through the port it came in on; @p r is valid for the call. node_bus thread.
 *  Called for the repeats of a held state too. Those are not input: the bus has
 *  counted what is (§5.8), so a sink must not report activity for every call. */
typedef void (*remappr_node_bus_fn_report_cb)(uint8_t src, const struct remappr_fn_report *r);

/** Take the members' function reports (NULL: no more). While one is set and this
 *  node is the coordinator, its HELLO shows REMAPPR_NODE_CAP_FN_REPORT; joined
 *  children are told when that changes. */
void remappr_node_bus_set_fn_report_sink(remappr_node_bus_fn_report_cb cb);
#endif

/**
 * Forget which keys this node has sent upstream as held: their owner dropped its own
 * record of them and will send no release, so the §5.2 snapshot would press them again
 * for good. A key relayed for a member below is let go early too. Any thread.
 */
#if defined(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
void remappr_node_bus_forget_held(void);
#else
static inline void remappr_node_bus_forget_held(void)
{
}
#endif

/**
 * Drive a port's presence-detect state by index, for transports without a
 * detect GPIO (cluster simulator / unit tests). Ports that declare detect-gpios
 * ignore this and follow the hardware line. @return 0 or -EINVAL on a bad index.
 */
int remappr_node_bus_set_detect(uint8_t port_index, bool present);

/** Number of enumerated node-bus ports. */
uint8_t remappr_node_bus_port_count(void);

/** True once the port at @p port_index has reached READY. */
bool remappr_node_bus_port_ready(uint8_t port_index);

/**
 * True when this node currently holds the input-consuming main role. With
 * CONFIG_REMAPPR_NODE_BUS_ELECTION this tracks the §6 election outcome (it can
 * change at runtime on failover/handover); otherwise it reflects the static
 * CONFIG_REMAPPR_NODE_BUS_MAIN pin.
 */
bool remappr_node_bus_is_main(void);

/**
 * Current node role bitmask (enum remappr_node_role from node_election.h). With
 * election disabled it is CLUSTER_MAIN or FOLLOWER per the config-blob override,
 * else the static pin.
 */
uint32_t remappr_node_bus_role(void);

/**
 * Snapshot of one peer's advertised role status (§N4b-2), observed from its
 * HELLO caps and the HEARTBEAT ROLE_STATUS tail. Consumed by the §N4b-3
 * cluster-diagnostics reader. @p seen is false until a status tail has been
 * parsed at least once (a pre-N4b-2 peer, or one not yet heard from).
 */
struct remappr_node_bus_peer_status {
	uint32_t caps;   /* peer HELLO caps (REMAPPR_NODE_CAP_*) */
	uint8_t  role;   /* 1 = coordinator, 0 = follower */
	uint16_t term;   /* peer election term (0 without election) */
	uint8_t  flags;  /* REMAPPR_NODE_HB_FLAG_* from the last heartbeat */
	bool     ready;  /* the port has reached READY (peer is live) */
	bool     seen;   /* a ROLE_STATUS tail has been parsed */
	uint32_t rx_drops; /* received bytes lost to a full RX ring since boot */
};

/**
 * Copy the peer status observed on port @p port_index into @p out. Lock-free
 * single-writer snapshot (the node_bus thread writes these fields; a diagnostics
 * reader on another thread gets a benign racy read of aligned scalars), matching
 * remappr_node_bus_port_ready(). @return 0, or -EINVAL on a bad index / NULL out.
 */
int remappr_node_bus_peer_status(uint8_t port_index,
				 struct remappr_node_bus_peer_status *out);

/**
 * Set the input-consuming role at runtime from the config blob (§29 personality
 * role_flags), taking precedence over the compile-time CONFIG_REMAPPR_NODE_BUS_MAIN
 * pin: @p coordinator true = this node merges followers' forwarded HID onto its
 * host link; false = it forwards its own resolved HID upstream. Intended for the
 * config-load path at boot; the node_bus thread reads the live value.
 *
 * With CONFIG_REMAPPR_NODE_BUS_ELECTION the §6 election owns the runtime role, so
 * this instead SEEDS the election starting score (N5b-5): a coordinator campaigns
 * at the USB top rank (like a static NB_MAIN pin), a follower at NONE. The seed is
 * latched when called before remappr_node_bus_init (the config-load path runs
 * first) and applied to the live score otherwise. @return 0.
 */
int remappr_node_bus_set_main(bool coordinator);

struct remappr_link_profile;
/**
 * Apply the effective link profile (§8, N6): override the §6 election cadence
 * (campaign / heartbeat / candidacy / demotion / handover) with the profile's
 * knobs, and (CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH) negotiate the profile's
 * node-bus baud with each capable peer. Latched when called before
 * remappr_node_bus_init (the config-load path runs first); after it, any thread
 * may call it: the profile is staged and the node_bus thread applies it on its
 * next tick. A port whose baud target does not change keeps its handshake. A
 * no-op when neither consumer is compiled in. @return 0 or -EINVAL on a NULL
 * profile.
 */
int remappr_node_bus_apply_link_profile(const struct remappr_link_profile *p);

/**
 * Raise or clear the BUSY heartbeat flag (§N5a role failover): while set, a
 * watcher grants this node an extended departure grace, so a planned stall — a
 * config COMMIT flash erase, a sleep window — is not mistaken for a departure.
 * Bracket a known stall with set_busy(true)/set_busy(false). @return 0, or
 * -ENOTSUP when CONFIG_REMAPPR_NODE_BUS_FAILOVER is disabled.
 */
int remappr_node_bus_set_busy(bool busy);

/**
 * Select the input-forwarding mode at runtime from the config blob (§N4c mode-A
 * personality fwd_mode): @p mode is REMAPPR_FWD_MODE_RESOLVED (mode B — forward
 * resolved HID usages, the default) or REMAPPR_FWD_MODE_PHYSICAL (mode A —
 * forward raw matrix positions for the coordinator to resolve through a cluster
 * keymap). A mode-A node advertises REMAPPR_NODE_CAP_POSITION in its HELLO so the
 * link negotiates position semantics per hop. Intended for the config-load path
 * at boot; the node_bus thread reads the live value when it builds a HELLO.
 * @return 0, or -ENOTSUP when CONFIG_REMAPPR_NODE_BUS_POSITION_FWD is disabled
 * (the build then stays byte-identical mode B).
 */
int remappr_node_bus_set_fwd_mode(uint8_t mode);

/**
 * Provision the 16-byte cluster pre-shared key (TBL_CLUSTER_SEC, §6 N5b) the
 * election/roster control plane authenticates with (HMAC-SHA256). Pass
 * @p psk = NULL or @p len = 0 to clear it (an unauthenticated cluster — the
 * wire then stays byte-identical to a pre-N5b build). Intended for the
 * config-load path at boot.
 * @return 0, -EINVAL for a key whose length is not REMAPPR_CLUSTER_PSK_LEN, or
 * -ENOTSUP when CONFIG_REMAPPR_NODE_BUS_ELECTION is disabled.
 */
int remappr_node_bus_set_cluster_psk(const uint8_t *psk, size_t len);

/** Whether this node holds a cluster key (CLUSTER.GET_INFO's KEY_HELD flag). */
bool remappr_node_bus_cluster_psk_present(void);

/**
 * Tell the node bus whether this node holds a RESOLVABLE whole-cluster map (§6
 * N5b): a designated mode-A coordinator does; a follower promoted to main by
 * election does not. A mode-A main without one retracts REMAPPR_NODE_CAP_POSITION
 * so its followers fall back to mode B rather than forwarding raw positions it
 * cannot place. Intended for the config-load path (from the cluster-map decode).
 * @return 0, or -ENOTSUP when CONFIG_REMAPPR_NODE_BUS_POSITION_FWD is disabled.
 */
int remappr_node_bus_set_cluster_resolvable(bool resolvable);

/** This node's id in the cluster: its node-id as the main, else the short-id
 *  its parent granted (0 before that). */
uint16_t remappr_node_bus_my_short_id(void);

#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
/** The short id the esb-peer port granted its member, 0 while none is joined
 *  (docs/plans/universal-device-model.md §8.4). Any thread. */
uint16_t remappr_node_bus_esb_member(void);

/**
 * Hand the member's input event (from its native radio packets) to the node-bus
 * thread, which takes it in as if read off the esb-peer port: src is set there.
 * Any thread. @return 0, or -EAGAIN when the queue is full.
 */
int remappr_node_bus_esb_input(const struct remappr_input_event *ev);
#endif

/* pattern-check: skip one public runtime request beside set_cluster_resolvable */
/**
 * Ask the node bus to re-send HELLO on every port, so peers re-negotiate what
 * this node advertises after a config COMMIT changed its forwarding mode or
 * cluster map, or a cluster verb changed its id or side; a main also floods its
 * roster. Safe from any thread: the node_bus thread sends it on its next pass.
 * @return 0, or -ENOTSUP when neither CONFIG_REMAPPR_NODE_BUS_POSITION_FWD nor
 * CONFIG_REMAPPR_CLUSTER is enabled (nothing a HELLO carries can change then).
 */
int remappr_node_bus_request_rehello(void);

/**
 * A member was removed by the user (F7-Q7): the coordinator makes a new cluster
 * key (epoch + 1), sends it to its sealed children and floods the roster under
 * it, so a wired member asks for it again. A link drop is not a removal; adding
 * a member or a failover keeps the key. Safe from any thread: the node_bus
 * thread does it on its next pass, if this node is the coordinator and holds a
 * key by then.
 * @return 0, -EPERM when this node is not the coordinator, or -ENOTSUP without
 * CONFIG_REMAPPR_CLUSTER_KEY_DEVICE.
 */
/** CLUSTER.FORGET's short-id for "the peer link's member", linked or not. */
#define REMAPPR_NODE_BUS_FORGET_PEER 0xFFFFU

/**
 * Remove member @p short_id (CLUSTER.FORGET, F7), coordinator only. When it is
 * a direct child on a sealed (peer) port it is told (CLUSTER_REMOVED); after a
 * short grace the peer bond is dropped (remappr_peer_forget) and, with a
 * device-made key, the cluster is re-keyed. The node_bus thread does it.
 * REMAPPR_NODE_BUS_FORGET_PEER forgets the peer link's member, linked or not.
 * @return 0, -EPERM (not the coordinator), -EINVAL (no such member), -EBUSY
 * (online but not a direct peer: unplug a wired member first; or a forget is
 * still running), -ENOTSUP (no peer link in this image).
 */
#if defined(CONFIG_REMAPPR_NODE_BUS_FORGET)
int remappr_node_bus_forget_member(uint16_t short_id);
#else
static inline int remappr_node_bus_forget_member(uint16_t short_id)
{
	(void)short_id;
	return -ENOTSUP;
}
#endif

/**
 * A cluster key from this node's own config (CLUSTER_KEY_APP, device JSON v2
 * F7): the coordinator holds it and hands it to the members like a device-made
 * one. @p committed: the app just committed this config (a different key turns
 * the key, epoch + 1); false at boot (it only seeds a node with no key). A
 * member ignores it. Safe from any thread; the node_bus thread applies it.
 * @return 0, or -ENOTSUP without CONFIG_REMAPPR_CLUSTER_KEY_XFER.
 */
#if defined(CONFIG_REMAPPR_CLUSTER_KEY_XFER)
int remappr_node_bus_offer_cluster_key(const uint8_t psk[16], bool committed);
#else
static inline int remappr_node_bus_offer_cluster_key(const uint8_t psk[16], bool committed)
{
	(void)psk;
	(void)committed;
	return -ENOTSUP;
}
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)
int remappr_node_bus_request_rekey(void);
#else
static inline int remappr_node_bus_request_rekey(void)
{
	return -ENOTSUP;
}
#endif

/* pattern-check: skip one public runtime setter beside set_cluster_resolvable */
/**
 * Retract this node's mode-A position capability at RUNTIME: a coordinator that
 * cannot place a forwarded position — an unmapped or hot-plugged follower absent
 * from the cluster map (a NO_NODE resolve) — drops the whole cluster to mode B so
 * every follower self-resolves to HID, instead of leaving that follower's keys
 * dead. Clears the cluster-resolvable flag and re-HELLOs so peers re-negotiate.
 * Idempotent (a no-op once retracted); persists until reconfiguration / reboot.
 * The complement of the config-time remappr_node_bus_set_cluster_resolvable().
 * @return 0, or -ENOTSUP when CONFIG_REMAPPR_NODE_BUS_POSITION_FWD is disabled.
 */
int remappr_node_bus_retract_position(void);

/**
 * Resolve a source short-id (INPUT_EVENT @c ev->src) to the hardware UID of the
 * node that owns it (§N4c mode-A coordinator dispatch). The main learns each
 * mode-A node's short-id -> UID as it grants the id at join; a mode-A RX resolve
 * then maps @p src to a UID and, via the cluster map (TBL_CLUSTER), to an
 * absolute cluster position. @p uid_out (when non-NULL) must hold at least
 * REMAPPR_CLUSTER_UID_MAX bytes and receives the UID; @p uid_len_out (when
 * non-NULL) receives its length.
 *
 * @return true and fills the outputs when @p src is a known mode-A source; false
 * for an unknown source (a relayed descendant, a mode-B node, or before its
 * join), for @p src == 0, or when CONFIG_REMAPPR_NODE_BUS_POSITION_FWD is off. A
 * false result is the RX path's NO_NODE drop.
 */
bool remappr_node_bus_src_uid(uint8_t src, uint8_t *uid_out, uint8_t *uid_len_out);

/* pattern-check: skip one public geometry setter beside set_cluster_resolvable */
/**
 * Declare this node's OWN input geometry (§N4c self-describing join): the matrix
 * it scans plus the encoders / pointing devices it reports. The node advertises it
 * in every HELLO (REMAPPR_NODE_CAP_GEOMETRY), so a coordinator can PLACE this node
 * in the cluster address space from what it says about itself rather than from a
 * static per-follower TBL_CLUSTER entry. Intended for the boot path, from the
 * node's devicetree-derived dimensions; a rows*cols of 0 (a headless / buttons-only
 * node) advertises nothing and the HELLO stays byte-identical to before.
 * @return 0, or -ENOTSUP when CONFIG_REMAPPR_NODE_BUS_POSITION_FWD is disabled.
 */
int remappr_node_bus_set_geometry(uint8_t rows, uint8_t cols,
				  uint16_t encoder_count, uint16_t pointer_count);

/**
 * Geometry a mode-A source declared in its HELLO (§N4c self-describing join), by
 * source short-id — the companion of @ref remappr_node_bus_src_uid, learned in the
 * same main-side grant. A coordinator uses it to size the position range it hands
 * an unmapped follower. Every out pointer may be NULL.
 *
 * @return true when @p src is a known mode-A source that ADVERTISED geometry;
 * false for an unknown source, for one whose firmware predates the tail (fall back
 * to the static map), or when CONFIG_REMAPPR_NODE_BUS_POSITION_FWD is off.
 */
bool remappr_node_bus_src_geometry(uint8_t src, uint8_t *rows_out, uint8_t *cols_out,
				   uint16_t *encoder_out, uint16_t *pointer_out);

/**
 * The HELLO caps (REMAPPR_NODE_CAP_*) of this node's parent: the peer on its
 * upstream port, 0 with no upstream or before its HELLO. A member checks it
 * before it sends a kind the parent may not take (MOTION, D5 ruling 6).
 */
uint32_t remappr_node_bus_upstream_caps(void);

/**
 * Whether this node forwards RAW physical positions upstream (§N4c mode A) right
 * now: true only for a FOLLOWER whose config selected fwd_mode PHYSICAL and whose
 * upstream coordinator advertised REMAPPR_NODE_CAP_POSITION (per-link negotiation).
 * The follower emit path uses it to send positions instead of resolved HID and to
 * suppress the resolved-HID forward; a coordinator, a degraded standalone-main, or
 * a link to a mode-B coordinator all return false (mode B). Always false when
 * CONFIG_REMAPPR_NODE_BUS_POSITION_FWD is off.
 */
bool remappr_node_bus_position_mode_active(void);

/**
 * Load an authoritative config blob into this node's dual-slot RAM store (§19),
 * so the node becomes a cluster source and advertises the blob's (version,
 * crc32) in its heartbeats. Requires CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE.
 * @return 0, -EINVAL if the blob is invalid/too large, or -ENOTSUP without it.
 */
int remappr_node_bus_load_config(const uint8_t *blob, size_t len);

/**
 * Where the node bus reads the config it serves to its children and hands the
 * one it pulled from its parent (docs/plans/universal-device-model.md §5.5). A real
 * image registers its config store (device_config); without one, an image with
 * CONFIG_REMAPPR_NODE_BUS_CONFIG_RAM_STORE uses the node bus's own RAM store.
 */
struct remappr_node_bus_config_src {
	/** The active blob. @return 0, or -ENOENT when none. Node-bus thread. */
	int (*active)(const uint8_t **blob, size_t *len);
	/** Adopt a pulled blob whose CRC matched. @return 0 when adopted,
	 *  -EINPROGRESS when the owner adopts it on its own thread and then calls
	 *  remappr_node_bus_config_adopted() (the blob stays valid until then),
	 *  or -REMAPPR_CLUSTER_REFUSE_* when it keeps its own. Node-bus thread. */
	int (*adopt)(const uint8_t *blob, size_t len);
};

/** Register the config source (once, before remappr_node_bus_init()). */
void remappr_node_bus_set_config_src(const struct remappr_node_bus_config_src *src);

/** The active config is now @p version / @p crc (0 / 0: none), after any commit
 *  of the source, pushed or pulled. Any thread. */
void remappr_node_bus_config_changed(uint32_t version, uint32_t crc);

/** Keys (rows x cols) the parent that served the blob being adopted declared in
 *  its HELLO, 0 when it declared none. Valid from adopt() to
 *  remappr_node_bus_config_adopted(). CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC only. */
uint16_t remappr_node_bus_config_src_positions(void);

/** An -EINPROGRESS adoption finished: 0, or -REMAPPR_CLUSTER_REFUSE_*. Any thread. */
void remappr_node_bus_config_adopted(int rc);

/**
 * §5.8 cluster power: follow the parent's power level (true) or run this node's
 * own clock (false, the default). The keyboard sets it while it is coordinated
 * and its config selects FOLLOW. Any thread; the node_bus thread applies it.
 * @return 0, or -ENOTSUP without CONFIG_REMAPPR_CLUSTER_POWER.
 */
int remappr_node_bus_set_power_follow(bool follow);

/** Active replicated config version (0 = none / config-sync disabled). */
uint32_t remappr_node_bus_config_version(void);

/** Active replicated config CRC32 (0 = none / config-sync disabled). */
uint32_t remappr_node_bus_config_crc(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_BUS_H_ */
